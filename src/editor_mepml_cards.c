// A mepml document's block cards (editor_mepml.h): what DrawPane's org card
// pass draws round its slides, header, boxes, abstracts, code blocks and
// their results, with the looks its style sheets give them.

#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "editor_mepml.h"
#include "editor_mepml_present.h"
#include "editor_mepml_runs.h"
#include "editor_org_cards.h"
#include "editor_state.h"

static int mepml_cards_codepoints(StrView s) {
    int n = 0;
    for (size_t i = 0; i < s.len; i++)
        if (((unsigned char)s.ptr[i] & 0xC0) != 0x80) ++n;
    return n;
}

// The widest of rows [from, to] (clipped to the buffer), in codepoints.
static int mepml_cards_widest(const BufferCore *buf, int from, int to) {
    const int n = (int)buf->lines.len;
    int cols = 0;
    for (int r = from < 0 ? 0 : from; r <= to && r < n; ++r) {
        const int c = mepml_cards_codepoints(str_view(&buf->lines.items[r]));
        if (c > cols) cols = c;
    }
    return cols;
}

// Row `r` with its blanks and tabs trimmed off both ends ("" off the buffer).
static StrView mepml_cards_trimmed(const BufferCore *buf, int r) {
    if (r < 0 || (size_t)r >= buf->lines.len) return sv_make("", 0);
    StrView l = str_view(&buf->lines.items[r]);
    size_t a = 0, z = l.len;
    while (a < z && (l.ptr[a] == ' ' || l.ptr[a] == '\t')) a++;
    while (z > a && (l.ptr[z - 1] == ' ' || l.ptr[z - 1] == '\t')) z--;
    return sv_make(l.ptr + a, z - a);
}

static void mepml_cards_color(const MepmlColor *c, OrgCardColor *out) { editor_mepml_card_color_of(c, out); }

typedef struct MepmlCardsCtx {
    EditorState *editor;
    const MepmlElementPaths *paths;
    const MepmlComputedList *rendered;
    const MepmlInts *block_nodes;
    MepmlCascade cascade;
    StrMap looks;  // key -> OrgCardLook * (boxed): one per distinct element
} MepmlCardsCtx;

static void mepml_cards_compute(MepmlCardsCtx *x, const MepmlElementPtrs *path, const MepmlComputed *parent,
                                MepmlComputed *out) {
    mepml_cascade_compute(&x->cascade, path->items, path->len, parent, out);
}

// The look of `element` under the node `parent` of the tree (-1: the
// document's root). Copied into *out (initialized).
static void mepml_cards_look_of(MepmlCardsCtx *x, int parent, const MepmlElement *element, OrgCardLook *out) {
    Str key = STR_INIT;
    str_appendf(&key, "%d|", parent);
    str_append(&key, str_view(&element->name));
    for (size_t i = 0; i < element->attrs.len; i++) {
        str_push(&key, '|');
        str_append(&key, str_view(&element->attrs.items[i].name));
        str_push(&key, '=');
        str_append(&key, str_view(&element->attrs.items[i].value));
    }
    OrgCardLook **found = strmap_get(&x->looks, str_view(&key));
    if (found) {
        org_card_look_copy(out, *found);
        str_free(&key);
        return;
    }
    MepmlElementPtrs path = {NULL, 0, 0};
    if (parent >= 0) mepml_element_paths_path(x->paths, parent, &path);
    MepmlComputed root;
    mepml_computed_init(&root);
    const MepmlComputed *from =
        parent >= 0 && (size_t)parent < x->rendered->len ? &x->rendered->items[parent] : &root;
    array_push(&path, element);
    MepmlComputed own, on, band, chip, title_style, option_style, button_style;
    mepml_cards_compute(x, &path, from, &own);
    MepmlElement active;
    mepml_element_init(&active);
    mepml_element_copy(&active, element);
    mepml_element_with(&active, SV_LIT(":active"), SV_LIT(""));
    path.items[path.len - 1] = &active;
    mepml_cards_compute(x, &path, from, &on);
    path.items[path.len - 1] = element;
    MepmlElement header, label, title, option, button;
    mepml_element_part(element, SV_LIT("header"), &header);
    mepml_element_part(element, SV_LIT("label"), &label);
    mepml_element_part(element, SV_LIT("title"), &title);
    mepml_element_part(element, SV_LIT("option"), &option);
    mepml_element_part(element, SV_LIT("button"), &button);
    array_push(&path, &header);
    mepml_cards_compute(x, &path, &own, &band);
    path.items[path.len - 1] = &label;
    mepml_cards_compute(x, &path, &own, &chip);
    path.items[path.len - 1] = &title;
    mepml_cards_compute(x, &path, &own, &title_style);
    path.items[path.len - 1] = &option;
    mepml_cards_compute(x, &path, &own, &option_style);
    path.items[path.len - 1] = &button;
    mepml_cards_compute(x, &path, &own, &button_style);

    OrgCardLook *look = xmalloc(sizeof *look);
    org_card_look_init(look);
    mepml_cards_color(&own.background, &look->wash);
    mepml_cards_color(&own.border_color, &look->border);
    mepml_cards_color(&on.border_color, &look->border_active);
    mepml_cards_color(&own.border_left_color, &look->stripe);
    mepml_cards_color(&band.background, &look->band);
    // The chip is the label's background, or its text colour as a block.
    MepmlColor none;
    mepml_color_init(&none);
    mepml_cards_color(chip.background.kind != MEPML_COLOR_NONE ? &chip.background
                      : chip.has_color                         ? &chip.color
                                                               : &none,
                      &look->chip);
    mepml_color_free(&none);
    // (With a background of its own, the label's colour is its words'.)
    if (chip.background.kind != MEPML_COLOR_NONE && chip.has_color) mepml_cards_color(&chip.color, &look->chip_text);
    if (title_style.has_color) mepml_cards_color(&title_style.color, &look->title);
    if (option_style.has_color) mepml_cards_color(&option_style.color, &look->option);
    // (Only a colour of the part's own: one inherited from the block is its text's.)
    if (button_style.has_color && !mepml_color_equal(&button_style.color, &own.color))
        mepml_cards_color(&button_style.color, &look->button);
    if (band.has_color && !mepml_color_equal(&band.color, &own.color)) mepml_cards_color(&band.color, &look->header_text);
    *(OrgCardLook **)strmap_put(&x->looks, str_view(&key), NULL) = look;
    org_card_look_copy(out, look);

    mepml_computed_free(&own);
    mepml_computed_free(&on);
    mepml_computed_free(&band);
    mepml_computed_free(&chip);
    mepml_computed_free(&title_style);
    mepml_computed_free(&option_style);
    mepml_computed_free(&button_style);
    mepml_element_free(&active);
    mepml_element_free(&header);
    mepml_element_free(&label);
    mepml_element_free(&title);
    mepml_element_free(&option);
    mepml_element_free(&button);
    mepml_computed_free(&root);
    free(path.items);
    str_free(&key);
}

// The node block `bi` is (-1 when the tree has none for it).
static int mepml_cards_block_node(const MepmlCardsCtx *x, size_t bi) {
    const int node = bi < x->block_nodes->len ? x->block_nodes->items[bi] : -1;
    return node >= 0 && (size_t)node < x->paths->nodes.len ? node : -1;
}

// The look of block `bi` (its own node of the tree); none when it has no node.
static void mepml_cards_look_of_block(MepmlCardsCtx *x, size_t bi, OrgCardLook *out) {
    const int node = mepml_cards_block_node(x, bi);
    if (node < 0) {
        org_card_look_free(out);
        org_card_look_init(out);
        return;
    }
    const MepmlElementNode *nd = &x->paths->nodes.items[node];
    mepml_cards_look_of(x, nd->parent, &nd->element, out);
}

static OrgBlockCard *mepml_cards_push(OrgBlockCardList *cards) {
    OrgBlockCard card;
    org_block_card_init(&card);
    array_push(cards, card);
    return &array_last(cards);
}

void editor_mepml_build_cards(EditorState *editor, const MepmlDocument *doc, OrgBlockCardList *cards) {
    org_block_cards_free(cards);
    const BufferCore *buf = editor_mepml_host_current_core(editor);
    const int n = (int)buf->lines.len;
    const int buffer_id = editor_mepml_host_current_buffer(editor);
    const bool presenting = editor_mepml_presenting(editor);
    // Each card's colours are its element's computed style (the sheets'
    // `background`, `border-color`, `border-left-color`; its `::header`
    // and `::label` parts for the title band and the kind chip; `:active`
    // for the outline while the cursor is in it).
    EditorMepmlParse *e = editor_mepml_current_styles(editor, true);
    MepmlCardsCtx x;
    x.editor = editor;
    x.paths = &e->paths;
    x.rendered = &e->styles_rendered;
    x.block_nodes = &e->block_nodes;
    strmap_init(&x.looks, sizeof(OrgCardLook *));
    {
        EditorMepmlSheetList sheets = {NULL, 0, 0};
        editor_mepml_sheets(editor, &sheets, NULL);
        mepml_cascade_init(&x.cascade);
        for (size_t i = 0; i < sheets.len; i++) mepml_cascade_add_sheet(&x.cascade, sheets.items[i]);
        editor_mepml_sheet_list_free(&sheets);
        if (presenting) {
            strlist_push(&x.cascade.media, SV_LIT("present"));
            strlist_push(&x.cascade.media, SV_LIT("slides"));
        } else {
            strlist_push(&x.cascade.media, SV_LIT("editor"));
        }
        strlist_push(&x.cascade.media, SV_LIT("screen"));
    }
    // A presented slide's output fences (the view's first row is the
    // cursor's blank): what is in them is drawn with no card round it.
    MepmlInts plain_fences = {NULL, 0, 0};
    editor_mepml_present_outputs(editor, &plain_fences);
    for (size_t i = 0; i < plain_fences.len; i++) plain_fences.items[i] += 1;
    const size_t nblocks = doc->blocks.len;

    // A slide: a card round everything on it, its `\slide(` line the
    // title bar ("Slide N" and the slide's title), its closing `)` the
    // floor. Pushed first, so its wash and outline go down under the cards
    // of the blocks it holds (DrawPane insets those inside it). A slide
    // still being typed (no closer yet) keeps its rules instead: it would
    // otherwise swallow every slide after it.
    MepmlSlides slides = {NULL, 0, 0};
    mepml_slides(doc, n, &slides);
    for (size_t si = 0; si < slides.len; si++) {
        const MepmlSlide *sl = &slides.items[si];
        if (!sl->closed) continue;
        OrgBlockCard *card = mepml_cards_push(cards);
        card->meta_row = card->begin_row = sl->line_start;
        card->end_row = sl->line_end;
        str_set(&card->kind, SV_LIT("slide"));
        // (Its chip is the slide's `::label`: "Slide %n" unless a sheet says.)
        str_clear(&card->chip);
        str_appendf(&card->chip, "Slide %d", sl->number);
        if (sl->first_block < nblocks && sl->first_block < e->block_nodes.len) {
            const MepmlComputed *label =
                editor_mepml_part_style(editor, e->block_nodes.items[sl->first_block], SV_LIT("label"));
            if (label->has_content) {
                Str num = STR_INIT;
                str_appendf(&num, "%d", sl->number);
                str_clear(&card->chip);
                mepml_style_expand_content(str_view(&label->content), str_view(&num), SV_LIT(""), str_view(&sl->title),
                                           &card->chip);
                str_free(&num);
            }
        }
        str_set(&card->title, str_view(&sl->title));
        card->content_cols = mepml_cards_widest(buf, sl->line_start, sl->line_end);
        card->fold_row = sl->line_start;
        if (sl->first_block < nblocks) mepml_cards_look_of_block(&x, sl->first_block, &card->look);
    }
    mepml_slides_free(&slides);
    // The header: runs of `//?` lines (the element they are in).
    {
        MepmlElement header;
        mepml_element_make(&header, SV_LIT("header"));
        for (size_t i = 0; i < nblocks;) {
            const MepmlBlock *b = &doc->blocks.items[i];
            if (b->origin.len || b->kind != MEPML_BLOCK_META) {
                i++;
                continue;
            }
            const int first = b->line_start;
            int last = b->line_end;
            size_t j = i + 1;
            for (; j < nblocks; j++) {
                const MepmlBlock *c = &doc->blocks.items[j];
                if (c->origin.len || c->kind != MEPML_BLOCK_META) continue;
                if (last + 1 != c->line_start) break;
                last = c->line_end;
            }
            OrgBlockCard *head = mepml_cards_push(cards);
            head->meta_row = head->begin_row = first;
            head->end_row = last;
            str_set(&head->kind, SV_LIT("header"));
            head->bare = true;
            mepml_cards_look_of(&x, e->paths.nodes.len == 0 ? -1 : 0, &header, &head->look);
            head->content_cols = mepml_cards_widest(buf, first, last);
            i = j;
        }
        mepml_element_free(&header);
    }
    // A box (\definition ...): a plain card in its kind's colour from its
    // opening line to its closing `)` -- the same line for one closed
    // where its text ends.
    {
        IntMap math_rows;
        intmap_init(&math_rows, sizeof(bool));
        for (size_t i = 0; i < nblocks; i++) {
            const MepmlBlock *b = &doc->blocks.items[i];
            if (b->origin.len == 0 && b->kind == MEPML_BLOCK_MATH_BLOCK)
                for (int r = b->line_start; r <= b->line_end; ++r) *(bool *)intmap_put(&math_rows, (uint64_t)(int64_t)r, NULL) = true;
        }
        MepmlSizes open = {NULL, 0, 0};
        for (size_t i = 0; i < nblocks; ++i) {
            const MepmlBlock *b = &doc->blocks.items[i];
            if (b->origin.len) continue;
            int first = -1, last = -1;
            size_t begin = 0;
            if (b->kind == MEPML_BLOCK_BOX_BEGIN && b->box_closed) {
                begin = i;
                first = b->line_start;
                last = b->line_end;
            } else if (b->kind == MEPML_BLOCK_BOX_BEGIN) {
                array_push(&open, i);
                continue;
            } else if (b->kind == MEPML_BLOCK_BOX_END && open.len) {
                begin = array_pop(&open);
                first = doc->blocks.items[begin].line_start;
                last = b->line_end;
            } else {
                continue;
            }
            const MepmlBlock *bb = &doc->blocks.items[begin];
            OrgBlockCard *card = mepml_cards_push(cards);
            card->meta_row = card->begin_row = first;
            card->end_row = last;
            str_set(&card->kind, SV_LIT("box"));
            card->bare = true;
            mepml_cards_look_of_block(&x, begin, &card->look);
            // Folded, it collapses to a bar naming it.
            mepml_box_label(str_view(&bb->keyword), &card->chip);
            {
                const int node = begin < e->block_nodes.len ? e->block_nodes.items[begin] : -1;
                const MepmlComputed *label = editor_mepml_part_style(editor, node, SV_LIT("label"));
                if (label->has_content) {
                    str_clear(&card->chip);
                    mepml_style_expand_content(str_view(&label->content), SV_LIT(""), str_view(&bb->keyword), SV_LIT(""),
                                               &card->chip);
                }
                // (A box with an end mark keeps the row of its `)` for it.)
                const MepmlComputed *end = editor_mepml_part_style(editor, node, SV_LIT("end"));
                card->end_mark = end->has_content && end->content.len > 0;
            }
            mepml_inline_plain_text(&bb->caption_inlines, &card->title);
            if (last > first) card->fold_row = first;
            // As wide as its text as drawn -- markup concealed, maths about as
            // wide as it typesets -- not as its source: display maths' TeX
            // and inline markup are far wider than what is on screen.
            for (int r = first; r <= last; ++r) {
                if (intmap_has(&math_rows, (uint64_t)(int64_t)r)) continue;
                const int cols = mepml_prose_columns(str_view(&buf->lines.items[r]));
                if (cols > card->content_cols) card->content_cols = cols;
            }
        }
        free(open.items);
        intmap_free(&math_rows);
    }
    // An abstract: a plain card of its own behind its prose.
    for (size_t i = 0; i < nblocks; i++) {
        const MepmlBlock *b = &doc->blocks.items[i];
        if (b->origin.len || b->kind != MEPML_BLOCK_ABSTRACT) continue;
        OrgBlockCard *card = mepml_cards_push(cards);
        card->meta_row = card->begin_row = b->line_start;
        card->end_row = b->line_end;
        str_set(&card->kind, SV_LIT("abstract"));
        card->bare = true;
        mepml_cards_look_of_block(&x, i, &card->look);
        card->content_cols = mepml_cards_widest(buf, b->line_start, b->line_end);
    }
    for (size_t i = 0; i < nblocks; i++) {
        const MepmlBlock *b = &doc->blocks.items[i];
        if (b->origin.len || b->kind != MEPML_BLOCK_CODE) continue;
        // The code itself: its `//?` option lines and ``` header become the
        // title bar (language chip, one chip per option, play button).
        OrgBlockCard *code = mepml_cards_push(cards);
        // The card starts at the fence: `//?` option lines above it stay
        // ordinary metadata lines rather than a tall, empty header band.
        code->begin_row = code->meta_row = b->code_line_start - 1;
        const int close = b->code_line_end + 1;
        code->end_row = sv_eq(mepml_cards_trimmed(buf, close), SV_LIT("```")) ? close : -1;
        str_set(&code->kind, SV_LIT("src"));
        code->is_src = true;
        str_set(&code->lang, str_view(&b->lang));
        // A figure's caption belongs under the figure; any other block's
        // titles its card.
        if (b->result_images.len == 0) str_set(&code->title, str_view(&b->caption));
        for (size_t k = 0; k < b->options.len; k++) {
            const MepmlOption *o = &b->options.items[k];
            if (o->line != code->begin_row) continue;
            OrgBlockOption opt;
            org_block_option_init(&opt);
            str_set(&opt.key, str_view(&o->name));
            str_set(&opt.value, str_view(&o->value.s));
            opt.row = o->line;
            array_push(&code->options, opt);
        }
        code->content_cols = mepml_cards_widest(buf, code->meta_row, code->end_row >= 0 ? code->end_row : n - 1);
        const int run_id = editor_mepml_run_at_fence(editor, buffer_id, code->begin_row, str_view(&b->code));
        code->term_run = run_id;
        code->fold_row = b->line_start;  // RecomputeMepmlFolds folds the option lines too
        for (size_t k = 0; k < plain_fences.len && !code->plain; k++) code->plain = plain_fences.items[k] == code->begin_row;
        mepml_cards_look_of_block(&x, i, &code->look);
        const int code_node = i < e->block_nodes.len ? e->block_nodes.items[i] : -1;
        const int results_parent =
            code_node >= 0 && (size_t)code_node < e->paths.nodes.len ? e->paths.nodes.items[code_node].parent : -1;
        // Its results: a card of their own, the `// result_begin:` and
        // `// result_end` markers standing in as its header and floor.
        if (b->result_line_start >= 0) {
            OrgBlockCard *out = mepml_cards_push(cards);
            out->meta_row = out->begin_row = b->result_line_start;
            out->end_row = b->result_line_end > b->result_line_start ? b->result_line_end : -1;
            const StrView fmt = str_view(&b->result_format);
            str_set(&out->kind, sv_eq(fmt, SV_LIT("html"))       ? SV_LIT("html")
                                : sv_eq(fmt, SV_LIT("terminal")) ? SV_LIT("terminal")
                                : sv_eq(fmt, SV_LIT("gui"))      ? SV_LIT("gui")
                                                                 : SV_LIT("output"));
            out->is_src = false;
            MepmlElement results;
            mepml_element_make_attr(&results, SV_LIT("results"), SV_LIT("format"), fmt.len ? fmt : SV_LIT("text"));
            mepml_cards_look_of(&x, results_parent, &results, &out->look);
            mepml_element_free(&results);
            out->term_run = run_id;
            // (A presented slide shows a block's results as they are.)
            out->plain = presenting;
            if (b->result_line_end > b->result_line_start) out->fold_row = b->result_line_start;
            // Rendered HTML is laid out to the text width; its source's
            // long lines must not widen the card.
            // Nor may a Markdown result's raw rows (they are laid out too).
            out->content_cols = sv_eq(fmt, SV_LIT("html")) || sv_eq(fmt, SV_LIT("markdown")) || run_id >= 0
                                    ? 0
                                    : mepml_cards_widest(buf, out->begin_row, b->result_line_end);
        }
    }
    free(plain_fences.items);
    for (size_t i = 0; i < strmap_len(&x.looks); i++) {
        OrgCardLook *look = *(OrgCardLook **)strmap_value_at(&x.looks, i);
        org_card_look_free(look);
        free(look);
    }
    strmap_free(&x.looks);
    mepml_cascade_free(&x.cascade);
}

// A row as drawn: a laid-out table row spans its whole grid (its padded
// cells can run wider than the markup), anything else its text.
static int mepml_cards_row_cols(const BufferCore *buf, const OrgTableGrid *grids, size_t ngrids, int r) {
    const int text = mepml_cards_codepoints(str_view(&buf->lines.items[r]));
    for (size_t i = 0; i < ngrids; i++) {
        const OrgTableGrid *g = &grids[i];
        if (r < g->start_row || r > g->end_row) continue;
        bool raw = false;
        for (size_t k = 0; k < g->raw_rows.len && !raw; k++) raw = g->raw_rows.items[k] == r;
        if (raw) break;
        return g->indent + g->width > text ? g->indent + g->width : text;
    }
    return text;
}

void editor_mepml_fit_cards(const BufferCore *buf, OrgBlockCard *cards, size_t ncards, const OrgTableGrid *grids,
                            size_t ngrids) {
    const int n = (int)buf->lines.len;
    for (size_t i = 0; i < ncards; ++i) {
        OrgBlockCard *code = &cards[i];
        if (!code->is_src || code->bare) continue;
        // editor_mepml_build_cards pushes a block's results card right after its code.
        if (i + 1 >= ncards || cards[i + 1].is_src || cards[i + 1].bare) continue;
        OrgBlockCard *out = &cards[i + 1];
        // Plain output and Markdown results (tables, prose) are drawn row by
        // row; HTML, a terminal and a program's window are laid out to fit.
        if (sv_eq(str_view(&out->kind), SV_LIT("output")) && out->term_run < 0) {
            const int last = out->end_row >= 0 ? out->end_row : n - 1;
            for (int r = out->begin_row < 0 ? 0 : out->begin_row; r <= last && r < n; ++r) {
                const int cols = mepml_cards_row_cols(buf, grids, ngrids, r);
                if (cols > out->content_cols) out->content_cols = cols;
            }
        }
        // A block and its results line up on one right edge.
        const int w = code->content_cols > out->content_cols ? code->content_cols : out->content_cols;
        code->content_cols = out->content_cols = w;
    }
    // A slide (or a box) is at least as wide as the widest card it holds.
    for (size_t s = 0; s < ncards; s++) {
        OrgBlockCard *slide = &cards[s];
        if (!sv_eq(str_view(&slide->kind), SV_LIT("slide")) && !sv_eq(str_view(&slide->kind), SV_LIT("box"))) continue;
        for (size_t i = 0; i < ncards; i++) {
            const OrgBlockCard *c = &cards[i];
            if (i != s && c->meta_row > slide->begin_row && c->end_row >= 0 && c->end_row < slide->end_row &&
                c->content_cols > slide->content_cols)
                slide->content_cols = c->content_cols;
        }
    }
}
