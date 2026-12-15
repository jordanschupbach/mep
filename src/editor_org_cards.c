// Org / Markdown block cards: the header parse behind DrawPane's title bar
// (editor_org_cards.h).
//
// Deliberately its own small scanner rather than a reuse of the babel
// src-block parse: that one answers "is this a babel src block, and what
// are its babel args" for *execution*, where anything unrecognized should
// simply not run. This one is for *display*, so it has the opposite bias
// -- it takes every `#+begin_X` shape org allows (any block word, any
// case, any indent), and whatever it can't make sense of it leaves as
// plain text rather than dropping.

#include "editor_org_cards.h"

#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "mepml_doc.h"
#include "mepml_style.h"
#include "notebook_doc.h"

// --- Records ------------------------------------------------------------------------

void org_block_option_init(OrgBlockOption *o) {
    str_init(&o->key);
    str_init(&o->value);
    o->row = 0;
}

void org_block_option_free(OrgBlockOption *o) {
    str_free(&o->key);
    str_free(&o->value);
    o->row = 0;
}

void org_block_option_copy(OrgBlockOption *dst, const OrgBlockOption *src) {
    if (dst == src) return;
    str_set(&dst->key, str_view(&src->key));
    str_set(&dst->value, str_view(&src->value));
    dst->row = src->row;
}

void org_block_option_move(OrgBlockOption *dst, OrgBlockOption *src) {
    if (dst == src) return;
    org_block_option_free(dst);
    *dst = *src;
    org_block_option_init(src);
}

void org_block_options_free(OrgBlockOptions *list) {
    for (size_t i = 0; i < list->len; i++) org_block_option_free(&list->items[i]);
    array_free(list);
}

void org_block_options_copy(OrgBlockOptions *dst, const OrgBlockOptions *src) {
    if (dst == src) return;
    for (size_t i = 0; i < dst->len; i++) org_block_option_free(&dst->items[i]);
    dst->len = 0;
    array_reserve(dst, src->len);
    for (size_t i = 0; i < src->len; i++) {
        org_block_option_init(&dst->items[i]);
        org_block_option_copy(&dst->items[i], &src->items[i]);
    }
    dst->len = src->len;
}

void org_block_card_init(OrgBlockCard *card) {
    org_card_look_init(&card->look);
    card->meta_row = 0;
    card->begin_row = 0;
    card->end_row = -1;
    str_init(&card->kind);
    card->is_src = false;
    str_init(&card->lang);
    str_init(&card->title);
    str_init(&card->chip);
    card->options.items = NULL;
    card->options.len = 0;
    card->options.cap = 0;
    card->content_cols = 0;
    card->bare = false;
    card->plain = false;
    card->end_mark = false;
    card->term_run = -1;
    card->fold_row = -1;
}

void org_block_card_free(OrgBlockCard *card) {
    org_card_look_free(&card->look);
    str_free(&card->kind);
    str_free(&card->lang);
    str_free(&card->title);
    str_free(&card->chip);
    org_block_options_free(&card->options);
}

void org_block_card_copy(OrgBlockCard *dst, const OrgBlockCard *src) {
    if (dst == src) return;
    org_card_look_copy(&dst->look, &src->look);
    dst->meta_row = src->meta_row;
    dst->begin_row = src->begin_row;
    dst->end_row = src->end_row;
    str_set(&dst->kind, str_view(&src->kind));
    dst->is_src = src->is_src;
    str_set(&dst->lang, str_view(&src->lang));
    str_set(&dst->title, str_view(&src->title));
    str_set(&dst->chip, str_view(&src->chip));
    org_block_options_copy(&dst->options, &src->options);
    dst->content_cols = src->content_cols;
    dst->bare = src->bare;
    dst->plain = src->plain;
    dst->end_mark = src->end_mark;
    dst->term_run = src->term_run;
    dst->fold_row = src->fold_row;
}

void org_block_card_move(OrgBlockCard *dst, OrgBlockCard *src) {
    if (dst == src) return;
    org_block_card_free(dst);
    *dst = *src;
    org_block_card_init(src);
}

void org_block_cards_free(OrgBlockCardList *list) {
    for (size_t i = 0; i < list->len; i++) org_block_card_free(&list->items[i]);
    array_free(list);
}

// --- Line parsing ----------------------------------------------------------------------

static bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r'; }
static bool IsAlnum(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool IsWordChar(char c) { return IsAlnum(c) || c == '_' || c == '-'; }
static char Lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }
static char Upper(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c; }

static size_t SkipWs(StrView s, size_t pos) {
    while (pos < s.len && IsSpace(s.ptr[pos])) pos++;
    return pos;
}

static bool MatchCi(StrView s, size_t pos, const char *lit) {
    const size_t n = strlen(lit);
    if (pos + n > s.len) return false;
    for (size_t k = 0; k < n; k++)
        if (Lower(s.ptr[pos + k]) != Lower(lit[k])) return false;
    return true;
}

// The rest of `s` from `pos` (clamped), as std::string::substr(min(size, pos)).
static StrView TailFrom(StrView s, size_t pos) { return pos >= s.len ? sv_make(s.ptr + s.len, 0) : sv_tail(s, pos); }

bool editor_org_parse_block_marker(StrView line, bool *is_begin, Str *word, Str *rest) {
    size_t i = SkipWs(line, 0);
    if (i + 1 >= line.len || line.ptr[i] != '#' || line.ptr[i + 1] != '+') return false;
    i += 2;
    if (MatchCi(line, i, "BEGIN_")) {
        *is_begin = true;
        i += 6;
    } else if (MatchCi(line, i, "END_")) {
        *is_begin = false;
        i += 4;
    } else {
        return false;
    }
    const size_t word_start = i;
    while (i < line.len && IsWordChar(line.ptr[i])) i++;
    if (i == word_start) return false;
    str_clear(word);
    for (size_t k = word_start; k < i; k++) str_push(word, Lower(line.ptr[k]));
    str_set(rest, TailFrom(line, SkipWs(line, i)));
    return true;
}

bool editor_org_parse_affiliated(StrView line, Str *key, Str *value) {
    size_t i = SkipWs(line, 0);
    if (i + 1 >= line.len || line.ptr[i] != '#' || line.ptr[i + 1] != '+') return false;
    i += 2;
    const size_t key_start = i;
    while (i < line.len && IsWordChar(line.ptr[i])) i++;
    if (i == key_start || i >= line.len || line.ptr[i] != ':') return false;
    str_clear(key);
    for (size_t k = key_start; k < i; k++) str_push(key, Upper(line.ptr[k]));
    i = SkipWs(line, i + 1);
    StrView v = TailFrom(line, i);
    while (v.len > 0 && IsSpace(v.ptr[v.len - 1])) v.len--;
    str_set(value, v);
    return true;
}

// Records one parsed key/value pair, replacing any earlier entry for the
// same key -- except `:var`, the one key org *accumulates* rather than
// overrides (`:var x=1 :var y=2` binds two variables, so collapsing them
// to the last one would silently drop a binding from the bar).
static void PushOption(OrgBlockOptions *out, StrView key, StrView value, int row) {
    while (value.len > 0 && IsSpace(value.ptr[value.len - 1])) value.len--;
    if (value.len >= 2 && ((value.ptr[0] == '"' && value.ptr[value.len - 1] == '"') ||
                           (value.ptr[0] == '\'' && value.ptr[value.len - 1] == '\'')))
        value = sv_sub(value, 1, value.len - 2);
    if (!sv_eq(key, SV_LIT("var"))) {
        for (size_t i = 0; i < out->len; i++) {
            OrgBlockOption *existing = &out->items[i];
            if (!sv_eq(str_view(&existing->key), key)) continue;
            str_set(&existing->value, value);
            existing->row = row;
            return;
        }
    }
    OrgBlockOption opt;
    org_block_option_init(&opt);
    str_set(&opt.key, key);
    str_set(&opt.value, value);
    opt.row = row;
    array_push(out, opt);
}

void editor_org_parse_header_args(StrView args, int row, OrgBlockOptions *out) {
    size_t i = 0;
    while (i < args.len) {
        // Find the next `:key` starting a token.
        while (i < args.len && !(args.ptr[i] == ':' && (i == 0 || IsSpace(args.ptr[i - 1])))) i++;
        if (i >= args.len) return;
        const size_t key_start = ++i;
        while (i < args.len && IsWordChar(args.ptr[i])) i++;
        if (i == key_start) continue;  // a stray ":" -- not a key
        const StrView key = sv_sub(args, key_start, i - key_start);
        // The value runs to the next token-boundary colon outside quotes.
        const size_t value_start = SkipWs(args, i);
        size_t j = value_start;
        char quote = 0;
        while (j < args.len) {
            const char c = args.ptr[j];
            if (quote != 0) {
                if (c == quote) quote = 0;
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == ':' && j > 0 && IsSpace(args.ptr[j - 1])) {
                break;
            }
            j++;
        }
        PushOption(out, key, value_start < args.len ? sv_sub(args, value_start, j - value_start) : sv_make(args.ptr, 0), row);
        i = j;
    }
}

// --- Markdown fences -----------------------------------------------------------------------

bool editor_md_fence_open(StrView line, Str *fence, Str *info) {
    size_t i = 0;
    while (i < line.len && i < 3 && line.ptr[i] == ' ') ++i;
    if (i >= line.len || (line.ptr[i] != '`' && line.ptr[i] != '~')) return false;
    const char c = line.ptr[i];
    size_t j = i;
    while (j < line.len && line.ptr[j] == c) ++j;
    if (j - i < 3) return false;
    const StrView rest = TailFrom(line, j);
    if (c == '`' && sv_find_char(rest, '`', 0) != SV_NPOS) return false;
    str_set(fence, sv_sub(line, i, j - i));
    str_set(info, rest);
    return true;
}

bool editor_md_fence_close(StrView line, StrView fence) {
    size_t i = 0;
    while (i < line.len && i < 3 && line.ptr[i] == ' ') ++i;
    size_t j = i;
    // (An empty fence reads as std::string's fence[0], a NUL.)
    const char mark = fence.len > 0 ? fence.ptr[0] : '\0';
    while (j < line.len && line.ptr[j] == mark) ++j;
    if (j - i < fence.len) return false;
    for (; j < line.len; j++)
        if (line.ptr[j] != ' ' && line.ptr[j] != '\t') return false;
    return true;
}

StrView editor_md_fence_lang(StrView info) {
    size_t i = 0;
    while (i < info.len && (info.ptr[i] == ' ' || info.ptr[i] == '\t' || info.ptr[i] == '{')) ++i;
    size_t j = i;
    while (j < info.len && !IsSpace(info.ptr[j]) && info.ptr[j] != ',' && info.ptr[j] != '}' && info.ptr[j] != '{') ++j;
    return sv_sub(info, i, j - i);
}

// --- The scan ------------------------------------------------------------------------------

// Display columns of a line: one per Unicode codepoint, which is exactly
// the unit DrawLineFast advances its fixed column grid by -- a byte count
// would over-measure any non-ASCII line and give it a card wider than the
// text actually drawn in it.
static int DisplayColumnsOf(StrView line) {
    int cols = 0;
    for (size_t i = 0; i < line.len; i++)
        if (((unsigned char)line.ptr[i] & 0xC0) != 0x80) cols++;
    return cols;
}

static void MeasureCard(OrgBlockCard *card, const StrView *lines, size_t n) {
    // The widest row the card encloses, in display columns. An
    // unterminated block (no closer yet) is measured to the end of the
    // buffer, matching the card DrawPane draws for it.
    const int measure_end = card->end_row >= 0 ? card->end_row : (int)n - 1;
    for (int r = card->meta_row; r <= measure_end && r < (int)n; r++) {
        const int cols = DisplayColumnsOf(lines[r]);
        if (cols > card->content_cols) card->content_cols = cols;
    }
}

static bool IsRmdChunkHeader(StrView line) {
    NbRmdChunkHeader h;
    nb_rmd_header_init(&h);
    const bool ok = nb_parse_rmd_chunk_header(line, &h, NULL);
    nb_rmd_header_free(&h);
    return ok;
}

static void ScanMarkdown(struct EditorState *editor, const StrView *lines, size_t n, bool rmd_notebook, OrgBlockCardList *out) {
    // A Markdown document's fenced code blocks are its cards: ``` or ~~~
    // to the matching closer, the info string's first word its language
    // (an `output` fence -- a block's results, as mep's Markdown export
    // writes them -- is a results card). Their colours are the sheet's
    // `code` / `results`, as a mepml block's are.
    Str fence = STR_INIT, info = STR_INIT;
    for (int row = 0; row < (int)n; row++) {
        if (!editor_md_fence_open(lines[row], &fence, &info)) continue;
        // In an .Rmd notebook a knitr chunk is drawn as a notebook cell
        // card (header left as editable text, In[n]/Run on it), so it gets
        // no fence card -- whose title bar would cover the ```{r} line.
        // Plain ``` fences in the prose keep theirs.
        if (rmd_notebook && IsRmdChunkHeader(lines[row])) {
            for (int r = row + 1; r < (int)n; r++) {
                if (editor_md_fence_close(lines[r], str_view(&fence))) {
                    row = r;
                    break;
                }
            }
            continue;
        }
        OrgBlockCard card;
        org_block_card_init(&card);
        card.begin_row = row;
        card.meta_row = row;
        str_set(&card.lang, editor_md_fence_lang(str_view(&info)));
        const bool results = sv_eq(str_view(&card.lang), SV_LIT("output"));
        card.is_src = !results;
        str_set(&card.kind, results ? SV_LIT("results") : SV_LIT("src"));
        if (results) str_clear(&card.lang);
        for (int r = row + 1; r < (int)n; r++) {
            if (!editor_md_fence_close(lines[r], str_view(&fence))) continue;
            card.end_row = r;
            break;
        }
        MeasureCard(&card, lines, n);
        MepmlElement element;
        mepml_element_make(&element, results ? SV_LIT("results") : SV_LIT("code"));
        if (card.lang.len > 0) mepml_element_with(&element, SV_LIT("lang"), str_view(&card.lang));
        editor_mepml_doc_card_look(editor, &element, SV_LIT("md"), &card.look);
        mepml_element_free(&element);
        if (card.end_row >= 0) row = card.end_row;
        array_push(out, card);
    }
    str_free(&fence);
    str_free(&info);
}

static bool IsCardKeyword(StrView key) {
    return sv_eq(key, SV_LIT("NAME")) || sv_eq(key, SV_LIT("CAPTION")) || sv_eq(key, SV_LIT("HEADER")) ||
           sv_eq(key, SV_LIT("HEADERS")) || sv_starts_with(key, SV_LIT("ATTR_"));
}

static void ScanOrg(struct EditorState *editor, const StrView *lines, size_t n, OrgBlockCardList *out) {
    Str word = STR_INIT, rest = STR_INIT, key = STR_INIT, value = STR_INIT, caption = STR_INIT;
    Str end_word = STR_INIT, end_rest = STR_INIT;
    ARRAY(int) meta_rows = ARRAY_INIT;
    for (int row = 0; row < (int)n; row++) {
        bool is_begin = false;
        if (!editor_org_parse_block_marker(lines[row], &is_begin, &word, &rest) || !is_begin) continue;
        OrgBlockCard card;
        org_block_card_init(&card);
        card.begin_row = row;
        card.meta_row = row;
        str_set(&card.kind, str_view(&word));
        card.is_src = sv_eq(str_view(&word), SV_LIT("src"));
        // Affiliated keywords stacked directly above the block: they're
        // part of its header (and so part of what the title bar stands in
        // for), which is why the card starts at the topmost one rather
        // than at `#+begin_`.
        meta_rows.len = 0;
        for (int r = row - 1; r >= 0; r--) {
            if (!editor_org_parse_affiliated(lines[r], &key, &value)) break;
            if (!IsCardKeyword(str_view(&key))) break;
            array_push(&meta_rows, r);
            card.meta_row = r;
        }
        // Read them back in *document* order even though they were found
        // walking upward, so "the last one wins" (both for a repeated
        // `#+HEADER:` key and for NAME/CAPTION) means the line closest to
        // the block, the way org itself reads a stack of them.
        str_clear(&caption);
        for (size_t mi = meta_rows.len; mi-- > 0;) {
            if (!editor_org_parse_affiliated(lines[meta_rows.items[mi]], &key, &value)) continue;
            const StrView k = str_view(&key);
            if (sv_eq(k, SV_LIT("NAME"))) str_set(&card.title, str_view(&value));
            else if (sv_eq(k, SV_LIT("CAPTION"))) str_set(&caption, str_view(&value));
            else if (sv_eq(k, SV_LIT("HEADER")) || sv_eq(k, SV_LIT("HEADERS")))
                editor_org_parse_header_args(str_view(&value), meta_rows.items[mi], &card.options);
        }
        if (card.title.len == 0) str_set(&card.title, str_view(&caption));
        // `#+begin_src <lang> <args>`: the language is the first token that
        // isn't itself a header arg, so a language-less block
        // (`#+begin_src :results none`, or any non-src block) doesn't
        // mistake its first `:key` for one.
        const StrView rv = str_view(&rest);
        size_t args_at = 0;
        if (card.is_src) {
            size_t k = SkipWs(rv, 0);
            if (k < rv.len && rv.ptr[k] != ':') {
                const size_t lang_start = k;
                while (k < rv.len && !IsSpace(rv.ptr[k])) k++;
                str_set(&card.lang, sv_sub(rv, lang_start, k - lang_start));
            }
            args_at = k;
        }
        // Header args written on the `#+begin_` line itself win over any
        // `#+HEADER:` line above it, matching org's own precedence -- the
        // merge replaces by key, and this runs last.
        editor_org_parse_header_args(TailFrom(rv, args_at), row, &card.options);
        // A `:title` header arg is a title, not an option to list twice.
        for (size_t oi = 0; oi < card.options.len; oi++) {
            if (!sv_eq(str_view(&card.options.items[oi].key), SV_LIT("title"))) continue;
            if (card.title.len == 0) str_set(&card.title, str_view(&card.options.items[oi].value));
            org_block_option_free(&card.options.items[oi]);
            memmove(&card.options.items[oi], &card.options.items[oi + 1], (card.options.len - oi - 1) * sizeof card.options.items[0]);
            card.options.len--;
            break;
        }
        // The matching closer. Scanning to it (rather than continuing from
        // the next row) also keeps a `#+begin_src` quoted *inside* an
        // example block's body from opening a card of its own.
        for (int r = row + 1; r < (int)n; r++) {
            bool end_is_begin = false;
            if (!editor_org_parse_block_marker(lines[r], &end_is_begin, &end_word, &end_rest)) continue;
            if (end_is_begin || !sv_eq(str_view(&end_word), str_view(&word))) continue;
            card.end_row = r;
            break;
        }
        if (card.end_row >= 0) row = card.end_row;
        MeasureCard(&card, lines, n);
        // A source block's colours are the sheet's for `code[lang=...]`,
        // as a mepml code block's are. A box's block (`#+begin_definition
        // Group` -- what mep's Org export writes `\definition(Group,` as;
        // `#+begin_box_axiom` for a kind of the document's own) is a box
        // card: `box[kind=...]`'s colours, labelled by its `::label`,
        // titled by the rest of its line. The other blocks (quote,
        // example, export ...) keep the painter's muted card.
        StrView box_kind = sv_make(word.ptr, 0);
        if (mepml_find_box_kind(str_view(&word))) box_kind = str_view(&word);
        else if (sv_starts_with(str_view(&word), SV_LIT("box_"))) box_kind = sv_tail(str_view(&word), 4);
        if (card.is_src) {
            MepmlElement element;
            mepml_element_make(&element, SV_LIT("code"));
            if (card.lang.len > 0) mepml_element_with(&element, SV_LIT("lang"), str_view(&card.lang));
            editor_mepml_doc_card_look(editor, &element, SV_LIT("org"), &card.look);
            mepml_element_free(&element);
        } else if (box_kind.len > 0) {
            MepmlElement box, label_part;
            mepml_element_make_attr(&box, SV_LIT("box"), SV_LIT("kind"), box_kind);
            editor_mepml_doc_card_look(editor, &box, SV_LIT("org"), &card.look);
            mepml_element_part(&box, SV_LIT("label"), &label_part);
            const MepmlElement chain[2] = {box, label_part};
            const MepmlComputed *label = editor_mepml_doc_sheet_style(editor, chain, 2, SV_LIT("org"));
            str_clear(&card.chip);
            if (label->has_content)
                mepml_style_expand_content(str_view(&label->content), SV_LIT(""), box_kind, SV_LIT(""), &card.chip);
            else
                mepml_box_label(box_kind, &card.chip);
            mepml_element_free(&label_part);
            mepml_element_free(&box);
            str_set(&card.kind, SV_LIT("box"));
            if (card.title.len == 0) {
                size_t a = 0, z = rv.len;
                while (a < z && (rv.ptr[a] == ' ' || rv.ptr[a] == '\t')) a++;
                while (z > a && (rv.ptr[z - 1] == ' ' || rv.ptr[z - 1] == '\t')) z--;
                if (a < z) str_set(&card.title, sv_sub(rv, a, z - a));
            }
        }
        array_push(out, card);
    }
    array_free(&meta_rows);
    str_free(&word);
    str_free(&rest);
    str_free(&key);
    str_free(&value);
    str_free(&caption);
    str_free(&end_word);
    str_free(&end_rest);
}

void editor_org_scan_block_cards(struct EditorState *editor, const StrView *lines, size_t n, EditorCardScanKind kind, bool rmd_notebook,
                                 OrgBlockCardList *out) {
    if (kind == EDITOR_CARDS_MARKDOWN) ScanMarkdown(editor, lines, n, rmd_notebook, out);
    else ScanOrg(editor, lines, n, out);
}
