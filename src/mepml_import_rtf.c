#include "mepml_import_rtf.h"
#include "mepml_import_text.h"
#include "mepml_import_office.h"
#include "base/array.h"
#include "mepml_doc.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

static bool digit(char c) { return isdigit((unsigned char)c) != 0; }
static bool alpha(char c) { return isalpha((unsigned char)c) != 0; }
static bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static void utf8(Str *out, unsigned cp) {
    if (cp < 0x80) {
        str_push(out, (char)cp);
    } else if (cp < 0x800) {
        str_push(out, (char)(0xC0u | (cp >> 6)));
        str_push(out, (char)(0x80u | (cp & 0x3Fu)));
    } else {
        str_push(out, (char)(0xE0u | (cp >> 12)));
        str_push(out, (char)(0x80u | ((cp >> 6) & 0x3Fu)));
        str_push(out, (char)(0x80u | (cp & 0x3Fu)));
    }
}

static unsigned cp1252(unsigned char c) {
    static const unsigned high[32] = {
        0x20AC, 0x81, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030, 0x160,
        0x2039, 0x152, 0x8D, 0x17D, 0x8F, 0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
        0x2013, 0x2014, 0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0x9D, 0x17E, 0x178
    };
    return c >= 0x80 && c < 0xA0 ? high[c - 0x80] : c;
}

static StrView word_at(StrView source, size_t *pos) {
    const size_t start = *pos;
    while (*pos < source.len && alpha(source.ptr[*pos])) ++*pos;
    return sv_sub(source, start, *pos - start);
}

static void open_group(StrView source, size_t *pos, const MepmlRtfReader *reader) {
    const size_t i = *pos;
    const bool optional = source.len - i >= 2 && source.ptr[i] == '\\' && source.ptr[i + 1] == '*';
    StrView destination = sv_make(NULL, 0);
    if (optional) {
        size_t lookahead = i + 2;
        while (lookahead < source.len && space(source.ptr[lookahead])) ++lookahead;
        if (lookahead < source.len && source.ptr[lookahead] == '\\') {
            ++lookahead;
            destination = word_at(source, &lookahead);
        }
        *pos += 2;
    }
    reader->open_group(reader->context, optional, destination);
}

static bool parameter_at(StrView source, size_t *pos, int *value) {
    const bool negative = *pos < source.len && source.ptr[*pos] == '-';
    if (negative) ++*pos;
    const size_t start = *pos;
    int n = 0;
    while (*pos < source.len && digit(source.ptr[*pos])) {
        if (*pos - start < 9) n = n * 10 + source.ptr[*pos] - '0';
        ++*pos;
    }
    *value = negative ? -n : n;
    return start != *pos;
}

static void codepoint(const MepmlRtfReader *reader, Str *buffer, unsigned cp) {
    str_clear(buffer);
    utf8(buffer, cp);
    reader->text(reader->context, str_view(buffer));
}

static void control(StrView source, size_t *pos, const MepmlRtfReader *reader, Str *buffer, int *skip) {
    if (*pos == source.len) return;
    const char c = source.ptr[*pos];
    if (alpha(c)) {
        const StrView word = word_at(source, pos);
        int value;
        const bool has_value = parameter_at(source, pos, &value);
        if (*pos < source.len && source.ptr[*pos] == ' ') ++*pos;
        if (has_value && sv_eq_cstr(word, "u")) {
            codepoint(reader, buffer, (unsigned)(value < 0 ? value + 65536 : value));
            *skip = reader->unicode_fallback_count(reader->context);
        } else if (!sv_eq_cstr(word, "chftn")) {
            reader->control_word(reader->context, word, has_value, value);
        }
        return;
    }
    ++*pos;
    switch (c) {
        case '\\':
        case '{':
        case '}':
            if (*skip > 0) --*skip;
            else reader->text(reader->context, sv_make(&c, 1));
            break;
        case '\'': {
            const StrView hex = sv_sub(source, *pos, 2);
            char z[3] = {0};
            for (size_t i = 0; i < hex.len; ++i) z[i] = hex.ptr[i];
            *pos += hex.len;
            if (*skip > 0) --*skip;
            else codepoint(reader, buffer, cp1252((unsigned char)strtoul(z, NULL, 16)));
            break;
        }
        case '~': reader->text(reader->context, SV_LIT(" ")); break;
        case '_': reader->text(reader->context, SV_LIT("-")); break;
        case '\r':
        case '\n': reader->control_word(reader->context, SV_LIT("par"), false, 0); break;
        default: break;
    }
}

void mepml_rtf_scan(StrView source, const MepmlRtfReader *reader) {
    size_t i = 0;
    int skip = 0;
    Str buffer = STR_INIT;
    while (i < source.len) {
        const char c = source.ptr[i++];
        switch (c) {
            case '{': open_group(source, &i, reader); continue;
            case '}': reader->close_group(reader->context); continue;
            case '\\': control(source, &i, reader, &buffer, &skip); continue;
            case '\n':
            case '\r': continue;
            default: break;
        }
        const bool colors = reader->in_color_table(reader->context);
        if (colors && c == ';') {
            reader->finish_color(reader->context);
        } else if (skip > 0) {
            --skip;
        } else {
            str_clear(&buffer);
            utf8(&buffer, cp1252((unsigned char)c));
            while (i < source.len) {
                const char next = source.ptr[i];
                if (next == '\\' || next == '{' || next == '}' || next == '\n' || next == '\r' ||
                    (colors && next == ';')) break;
                ++i;
                utf8(&buffer, cp1252((unsigned char)next));
            }
            reader->text(reader->context, str_view(&buffer));
        }
    }
    str_free(&buffer);
}

void mepml_rtf_decode_picture(StrView hex, Str *out) {
    int high = -1;
    for (size_t i = 0; i < hex.len; ++i) {
        const char c = hex.ptr[i];
        int digit_value;
        if (c >= '0' && c <= '9') digit_value = c - '0';
        else if (c >= 'a' && c <= 'f') digit_value = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') digit_value = c - 'A' + 10;
        else continue;
        if (high < 0) high = digit_value;
        else {
            str_push(out, (char)(high * 16 + digit_value));
            high = -1;
        }
    }
}

MepmlRtfGroup mepml_rtf_group(void) {
    return (MepmlRtfGroup){.size = 24, .character_style = -1};
}

MepmlRtfState mepml_rtf_state(void) {
    return (MepmlRtfState){.outline = -1, .default_size = 24, .unicode_count = 1};
}

bool mepml_rtf_optional_destination(StrView word, MepmlRtfDestination parent) {
    static const char *const known[] = {
        "footnote", "fldinst", "bkmkstart", "userprops", "picprop", "shppict", "mepmlresult"
    };
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); ++i)
        if (sv_eq_cstr(word, known[i])) return true;
    return parent == RTF_STYLES && sv_eq_cstr(word, "cs");
}

typedef enum Word {
    WORD_UNKNOWN, WORD_PAR, WORD_LINE, WORD_TAB, WORD_CELL, WORD_ROW, WORD_INTBL, WORD_TROWD,
    WORD_TRHDR, WORD_PARD, WORD_PLAIN, WORD_BOLD, WORD_ITALIC, WORD_UNDERLINE, WORD_ULNONE,
    WORD_STRIKE, WORD_SUPER, WORD_SUB, WORD_NOSUPERSUB, WORD_FS, WORD_CF, WORD_HIGHLIGHT,
    WORD_FONT, WORD_STYLE, WORD_CHAR_STYLE, WORD_OUTLINE, WORD_LIST_LEVEL, WORD_FI, WORD_LI,
    WORD_BORDER, WORD_QL, WORD_QC, WORD_QR, WORD_UC, WORD_COLOR, WORD_FONT_TABLE, WORD_COLOR_TABLE,
    WORD_STYLES, WORD_TITLE, WORD_SKIP, WORD_FOOTNOTE, WORD_FIELD_INSTRUCTION, WORD_FIELD_RESULT,
    WORD_LIST_TEXT, WORD_PICTURE, WORD_RESULT, WORD_BOOKMARK, WORD_PROPERTY_NAME, WORD_STATIC_VALUE,
    WORD_PROPERTY_KEY, WORD_PROPERTY_VALUE, WORD_EMDASH, WORD_ENDASH, WORD_BULLET, WORD_LQUOTE,
    WORD_RQUOTE, WORD_LDBLQUOTE, WORD_RDBLQUOTE
} Word;

static Word lookup_word(StrView word) {
    static const struct {
        const char *name;
        Word id;
    } words[] = {
        {"b", WORD_BOLD}, {"bkmkend", WORD_SKIP}, {"bkmkstart", WORD_BOOKMARK}, {"blue", WORD_COLOR},
        {"brdrb", WORD_BORDER}, {"bullet", WORD_BULLET}, {"cell", WORD_CELL}, {"cf", WORD_CF},
        {"colorschememapping", WORD_SKIP}, {"colortbl", WORD_COLOR_TABLE}, {"cs", WORD_CHAR_STYLE},
        {"datastore", WORD_SKIP}, {"emdash", WORD_EMDASH}, {"endash", WORD_ENDASH}, {"f", WORD_FONT},
        {"fi", WORD_FI}, {"fldinst", WORD_FIELD_INSTRUCTION}, {"fldrslt", WORD_FIELD_RESULT},
        {"fonttbl", WORD_FONT_TABLE}, {"footer", WORD_SKIP}, {"footerl", WORD_SKIP}, {"footerr", WORD_SKIP},
        {"footnote", WORD_FOOTNOTE}, {"fs", WORD_FS}, {"generator", WORD_SKIP}, {"green", WORD_COLOR},
        {"header", WORD_SKIP}, {"headerl", WORD_SKIP}, {"headerr", WORD_SKIP}, {"highlight", WORD_HIGHLIGHT},
        {"i", WORD_ITALIC}, {"ilvl", WORD_LIST_LEVEL}, {"info", WORD_SKIP}, {"intbl", WORD_INTBL},
        {"latentstyles", WORD_SKIP}, {"ldblquote", WORD_LDBLQUOTE}, {"li", WORD_LI}, {"line", WORD_LINE},
        {"listoverridetable", WORD_SKIP}, {"listtable", WORD_SKIP}, {"listtext", WORD_LIST_TEXT},
        {"lquote", WORD_LQUOTE}, {"mepmlresult", WORD_RESULT}, {"nonshppict", WORD_SKIP},
        {"nosupersub", WORD_NOSUPERSUB}, {"object", WORD_SKIP}, {"outlinelevel", WORD_OUTLINE},
        {"par", WORD_PAR}, {"pard", WORD_PARD}, {"pgdsctbl", WORD_SKIP}, {"pict", WORD_PICTURE},
        {"plain", WORD_PLAIN}, {"pn", WORD_SKIP}, {"pnseclvl", WORD_SKIP}, {"pntext", WORD_LIST_TEXT},
        {"propname", WORD_PROPERTY_NAME}, {"qc", WORD_QC}, {"ql", WORD_QL}, {"qr", WORD_QR},
        {"rdblquote", WORD_RDBLQUOTE}, {"red", WORD_COLOR}, {"row", WORD_ROW}, {"rquote", WORD_RQUOTE},
        {"rsidtbl", WORD_SKIP}, {"s", WORD_STYLE}, {"sn", WORD_PROPERTY_KEY}, {"staticval", WORD_STATIC_VALUE},
        {"strike", WORD_STRIKE}, {"striked", WORD_STRIKE}, {"stylesheet", WORD_STYLES}, {"sub", WORD_SUB},
        {"super", WORD_SUPER}, {"sv", WORD_PROPERTY_VALUE}, {"tab", WORD_TAB}, {"themedata", WORD_SKIP},
        {"title", WORD_TITLE}, {"trhdr", WORD_TRHDR}, {"trowd", WORD_TROWD}, {"uc", WORD_UC},
        {"ul", WORD_UNDERLINE}, {"uld", WORD_UNDERLINE}, {"uldb", WORD_UNDERLINE}, {"ulnone", WORD_ULNONE},
        {"ulw", WORD_UNDERLINE}, {"xmlnstbl", WORD_SKIP},
    };
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
        if (sv_eq_cstr(word, words[i].name)) return words[i].id;
    return WORD_UNKNOWN;
}

static void set_marker(MepmlRtfGroup *group, unsigned marker, bool on) {
    if (on) group->markers |= marker;
    else group->markers &= ~marker;
}

MepmlRtfControl mepml_rtf_control(MepmlRtfState *state, MepmlRtfGroup *group, StrView word,
                                 bool has_value, int value, bool in_footnote) {
    const bool on = !has_value || value != 0;
    if (group->dest == RTF_PICTURE) {
        if (sv_eq_cstr(word, "pngblip")) return (MepmlRtfControl){RTF_PICTURE_EXTENSION, "png"};
        if (sv_eq_cstr(word, "jpegblip")) return (MepmlRtfControl){RTF_PICTURE_EXTENSION, "jpg"};
        if (sv_eq_cstr(word, "bin")) group->dest = RTF_SKIP;
        return (MepmlRtfControl){0};
    }
    switch (lookup_word(word)) {
        case WORD_PAR:
            if (group->dest == RTF_FOOTNOTE) return (MepmlRtfControl){RTF_LINE, NULL};
            if (group->dest == RTF_NORMAL) return (MepmlRtfControl){RTF_PARAGRAPH, NULL};
            break;
        case WORD_LINE:
            if (group->dest == RTF_NORMAL || group->dest == RTF_FOOTNOTE)
                return (MepmlRtfControl){RTF_LINE, NULL};
            break;
        case WORD_TAB: return (MepmlRtfControl){RTF_TEXT, group->dest == RTF_LIST_TEXT ? "" : " "};
        case WORD_CELL:
            if (group->dest == RTF_NORMAL) return (MepmlRtfControl){RTF_CELL, NULL};
            break;
        case WORD_ROW:
            if (group->dest == RTF_NORMAL) return (MepmlRtfControl){RTF_ROW, NULL};
            break;
        case WORD_INTBL: state->in_table = true; break;
        case WORD_TROWD: state->in_table = true; state->row_header = false; break;
        case WORD_TRHDR: state->row_header = true; break;
        case WORD_PARD:
            if (group->dest == RTF_NORMAL) {
                state->in_table = false;
                state->outline = -1;
                state->style = state->list_level = state->first_indent = state->left_indent = 0;
                state->border = false;
                state->alignment = 0;
            }
            break;
        case WORD_PLAIN: {
            const MepmlRtfDestination dest = group->dest;
            *group = mepml_rtf_group();
            group->dest = dest;
            break;
        }
        case WORD_BOLD: set_marker(group, MEPML_MARK_BOLD, on); break;
        case WORD_ITALIC: set_marker(group, MEPML_MARK_ITALIC, on); break;
        case WORD_UNDERLINE: set_marker(group, MEPML_MARK_UNDERLINE, on); break;
        case WORD_ULNONE: set_marker(group, MEPML_MARK_UNDERLINE, false); break;
        case WORD_STRIKE: set_marker(group, MEPML_MARK_STRIKE, on); break;
        case WORD_SUPER:
            set_marker(group, MEPML_MARK_SUPER, on);
            set_marker(group, MEPML_MARK_SUB, false);
            break;
        case WORD_SUB:
            set_marker(group, MEPML_MARK_SUB, on);
            set_marker(group, MEPML_MARK_SUPER, false);
            break;
        case WORD_NOSUPERSUB: set_marker(group, MEPML_MARK_SUPER | MEPML_MARK_SUB, false); break;
        case WORD_FS:
            if (group->dest != RTF_STYLES) group->size = value;
            else if (!state->style_definition) state->default_size = value;
            break;
        case WORD_CF: group->color = value; break;
        case WORD_HIGHLIGHT: set_marker(group, MEPML_MARK_HIGHLIGHT, value != 0); break;
        case WORD_FONT:
            if (group->dest == RTF_FONT_TABLE) state->font_definition = value;
            else group->font = value;
            break;
        case WORD_STYLE:
            if (group->dest == RTF_STYLES) state->style_definition = value;
            else if (group->dest == RTF_NORMAL) state->style = value;
            break;
        case WORD_CHAR_STYLE:
            if (group->dest == RTF_STYLES) state->style_definition = value;
            else group->character_style = value;
            break;
        case WORD_OUTLINE:
            if (group->dest == RTF_NORMAL) state->outline = value;
            break;
        case WORD_LIST_LEVEL: state->list_level = value; break;
        case WORD_FI: state->first_indent = value; break;
        case WORD_LI: state->left_indent = value; break;
        case WORD_BORDER: state->border = true; break;
        case WORD_QL: state->alignment = 1; break;
        case WORD_QC: state->alignment = 2; break;
        case WORD_QR: state->alignment = 3; break;
        case WORD_UC: state->unicode_count = value; break;
        case WORD_COLOR: return (MepmlRtfControl){RTF_COLOR_COMPONENT, NULL};
        case WORD_FONT_TABLE: group->dest = RTF_FONT_TABLE; break;
        case WORD_COLOR_TABLE: group->dest = RTF_COLOR_TABLE; break;
        case WORD_STYLES: group->dest = RTF_STYLES; break;
        case WORD_TITLE:
            if (group->dest == RTF_SKIP) {
                group->dest = RTF_TITLE;
                return (MepmlRtfControl){RTF_CAPTURE_TEXT, NULL};
            }
            break;
        case WORD_SKIP: group->dest = RTF_SKIP; break;
        case WORD_FOOTNOTE: group->dest = RTF_FOOTNOTE; return (MepmlRtfControl){RTF_CAPTURE_FOOTNOTE, NULL};
        case WORD_FIELD_INSTRUCTION:
            group->dest = RTF_FIELD_INSTRUCTION;
            return (MepmlRtfControl){RTF_CAPTURE_FIELD, NULL};
        case WORD_FIELD_RESULT:
            group->dest = in_footnote ? RTF_FOOTNOTE : RTF_NORMAL;
            return (MepmlRtfControl){RTF_FIELD_RESULT, NULL};
        case WORD_LIST_TEXT: group->dest = RTF_LIST_TEXT; return (MepmlRtfControl){RTF_CAPTURE_LIST, NULL};
        case WORD_PICTURE: group->dest = RTF_PICTURE; return (MepmlRtfControl){RTF_CAPTURE_PICTURE, NULL};
        case WORD_RESULT: state->next_result = true; break;
        case WORD_BOOKMARK: group->dest = RTF_BOOKMARK; return (MepmlRtfControl){RTF_CAPTURE_TEXT, NULL};
        case WORD_PROPERTY_NAME: group->dest = RTF_PROPERTY_NAME; return (MepmlRtfControl){RTF_CAPTURE_TEXT, NULL};
        case WORD_STATIC_VALUE: group->dest = RTF_STATIC_VALUE; return (MepmlRtfControl){RTF_CAPTURE_TEXT, NULL};
        case WORD_PROPERTY_KEY: group->dest = RTF_PROPERTY_KEY; return (MepmlRtfControl){RTF_CAPTURE_TEXT, NULL};
        case WORD_PROPERTY_VALUE: group->dest = RTF_PROPERTY_VALUE; return (MepmlRtfControl){RTF_CAPTURE_TEXT, NULL};
        case WORD_EMDASH: return (MepmlRtfControl){RTF_TEXT, "—"};
        case WORD_ENDASH: return (MepmlRtfControl){RTF_TEXT, "–"};
        case WORD_BULLET: return (MepmlRtfControl){RTF_TEXT, "•"};
        case WORD_LQUOTE: return (MepmlRtfControl){RTF_TEXT, "‘"};
        case WORD_RQUOTE: return (MepmlRtfControl){RTF_TEXT, "’"};
        case WORD_LDBLQUOTE: return (MepmlRtfControl){RTF_TEXT, "“"};
        case WORD_RDBLQUOTE: return (MepmlRtfControl){RTF_TEXT, "”"};
        case WORD_UNKNOWN: break;
    }
    return (MepmlRtfControl){0};
}

MepmlRtfParagraphKind mepml_rtf_paragraph_kind(StrView style, int outline, int *level) {
    *level = outline >= 0 ? outline + 1 : 0;
    if (sv_starts_with(style, SV_LIT("heading "))) {
        Str depth = str_from(sv_sub(style, 8, style.len - 8));
        const int value = atoi(str_cstr(&depth));
        str_free(&depth);
        *level = value < 1 ? 1 : value;
        return RTF_HEADING;
    }
    static const struct {
        const char *style;
        MepmlRtfParagraphKind kind;
    } names[] = {
        {"title", RTF_STYLE_TITLE}, {"subtitle", RTF_SUBTITLE}, {"author", RTF_AUTHOR}, {"date", RTF_DATE},
        {"toc heading", RTF_TOC_HEADING}, {"abstract title", RTF_ABSTRACT_TITLE}, {"abstract", RTF_ABSTRACT},
        {"source code", RTF_CODE}, {"verbatim", RTF_CODE}, {"quote", RTF_QUOTE}, {"block text", RTF_QUOTE},
        {"caption", RTF_CAPTION}, {"bibliography", RTF_BIBLIOGRAPHY}, {"math display", RTF_MATH_DISPLAY}
    };
    if (sv_starts_with(style, SV_LIT("toc ")) && !sv_eq_cstr(style, "toc heading")) return RTF_TOC;
    if (sv_find(style, SV_LIT("preformatted"), 0) != SV_NPOS) return RTF_CODE;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (sv_eq_cstr(style, names[i].style)) return names[i].kind;
    return *level > 0 && *level <= 6 ? RTF_HEADING : RTF_BODY;
}

size_t mepml_rtf_list_marker(StrView first_run) {
    static const char *const bullets[] = {"• ", "◦ ", "▪ ", "– ", "- ", "* "};
    for (size_t i = 0; i < sizeof(bullets) / sizeof(bullets[0]); ++i) {
        const StrView bullet = sv_from_cstr(bullets[i]);
        if (sv_starts_with(first_run, bullet)) return bullet.len;
    }
    size_t digits = 0;
    while (digits < first_run.len && digit(first_run.ptr[digits])) ++digits;
    if (digits && first_run.len - digits >= 2 && (first_run.ptr[digits] == '.' || first_run.ptr[digits] == ')') &&
        first_run.ptr[digits + 1] == ' ') return digits + 2;
    return 0;
}

bool mepml_rtf_text_rule(StrView text) {
    size_t count = 0, i = 0;
    while (i < text.len) {
        const StrView tail = sv_sub(text, i, text.len - i);
        if (sv_starts_with(tail, SV_LIT("—")) || sv_starts_with(tail, SV_LIT("–")) ||
            sv_starts_with(tail, SV_LIT("─"))) i += 3;
        else if (text.ptr[i] == '-' || text.ptr[i] == '_') ++i;
        else return false;
        ++count;
    }
    return count >= 3;
}

MepmlRtfField mepml_rtf_field(StrView instruction) {
    const size_t image = sv_find(instruction, SV_LIT("INCLUDEPICTURE"), 0);
    if (image != SV_NPOS) {
        const size_t open = sv_find_char(instruction, '"', image);
        const size_t close = open == SV_NPOS ? SV_NPOS : sv_find_char(instruction, '"', open + 1);
        if (close != SV_NPOS)
            return (MepmlRtfField){RTF_FIELD_IMAGE, sv_sub(instruction, open + 1, close - open - 1), false};
        return (MepmlRtfField){0};
    }
    const size_t link = sv_find(instruction, SV_LIT("HYPERLINK"), 0);
    if (link == SV_NPOS) return (MepmlRtfField){0};
    StrView target = {0}, tip = {0};
    bool anchor = false, tip_next = false, has_target = false;
    for (size_t i = link + 9; i < instruction.len; ++i) {
        const char c = instruction.ptr[i];
        if (c == '\\' && i + 1 < instruction.len) {
            const char flag = instruction.ptr[++i];
            if (flag == 'l') anchor = true;
            if (flag == 'o') tip_next = true;
        } else if (c == '"') {
            const size_t close = sv_find_char(instruction, '"', i + 1);
            if (close == SV_NPOS) break;
            const StrView value = sv_sub(instruction, i + 1, close - i - 1);
            if (tip_next) {
                tip = value;
                tip_next = false;
            } else if (!has_target) {
                target = value;
                has_target = true;
            }
            i = close;
        }
    }
    if (!has_target) return (MepmlRtfField){0};
    if (anchor && sv_starts_with(target, SV_LIT("ref_"))) {
        const StrView key = sv_sub(target, 4, target.len - 4);
        if (sv_eq_cstr(tip, "\\cite")) return (MepmlRtfField){RTF_FIELD_CITE, key, true};
        if (sv_eq_cstr(tip, "\\citep")) return (MepmlRtfField){RTF_FIELD_CITE_P, key, true};
    }
    return (MepmlRtfField){RTF_FIELD_LINK, target, anchor};
}

void mepml_rtf_captures_init(MepmlRtfCaptures *capture) {
    *capture = (MepmlRtfCaptures){0};
    capture->current.group = mepml_rtf_group();
    intmap_init(&capture->fonts, sizeof(Str));
    intmap_init(&capture->styles, sizeof(Str));
}

void mepml_rtf_captures_free(MepmlRtfCaptures *capture) {
    for (size_t i = 0; i < capture->depth; ++i) str_free(&capture->stack[i].link);
    free(capture->stack);
    str_free(&capture->current.link);
    str_free(&capture->text);
    str_free(&capture->instruction);
    str_free(&capture->list_text);
    str_free(&capture->picture_hex);
    str_free(&capture->color_components);
    strlist_free(&capture->colors);
    strlist_free(&capture->bookmarks);
    mepml_rtf_images_free(&capture->images);
    str_free(&capture->title);
    str_free(&capture->picture_extension);
    str_free(&capture->picture_alt);
    str_free(&capture->property_key);
    str_free(&capture->property_name);
    for (size_t i = 0; i < intmap_len(&capture->fonts); ++i) str_free(intmap_value_at(&capture->fonts, i));
    for (size_t i = 0; i < intmap_len(&capture->styles); ++i) str_free(intmap_value_at(&capture->styles, i));
    intmap_free(&capture->fonts);
    intmap_free(&capture->styles);
    *capture = (MepmlRtfCaptures){0};
}

void mepml_rtf_open_group(MepmlRtfState *state, MepmlRtfCaptures *capture, bool optional, StrView destination) {
    const MepmlRtfDestination parent = capture->current.group.dest;
    capture->stack = array_grow_(capture->stack, &capture->stack_capacity, capture->depth + 1,
                                 sizeof(*capture->stack));
    capture->stack[capture->depth++] = (MepmlRtfFrame){
        capture->current.group, str_from(str_view(&capture->current.link))
    };
    if (parent == RTF_STYLES) state->style_definition = 0;
    if (optional && !mepml_rtf_optional_destination(destination, parent)) capture->current.group.dest = RTF_SKIP;
}

MepmlRtfDestination mepml_rtf_close_group(MepmlRtfCaptures *capture) {
    const MepmlRtfDestination ending = capture->current.group.dest;
    str_free(&capture->current.link);
    if (capture->depth) capture->current = capture->stack[--capture->depth];
    else capture->current = (MepmlRtfFrame){.group = mepml_rtf_group()};
    return ending;
}

bool mepml_rtf_capture_text(MepmlRtfCaptures *capture, StrView text) {
    switch (capture->current.group.dest) {
        case RTF_NORMAL:
        case RTF_FOOTNOTE: return true;
        case RTF_LIST_TEXT: str_append(&capture->list_text, text); break;
        case RTF_FIELD_INSTRUCTION: str_append(&capture->instruction, text); break;
        case RTF_PICTURE: str_append(&capture->picture_hex, text); break;
        case RTF_FONT_TABLE:
        case RTF_STYLES:
        case RTF_TITLE:
        case RTF_BOOKMARK:
        case RTF_PROPERTY_NAME:
        case RTF_STATIC_VALUE:
        case RTF_PROPERTY_KEY:
        case RTF_PROPERTY_VALUE: str_append(&capture->text, text); break;
        case RTF_COLOR_TABLE:
        case RTF_SKIP: break;
    }
    return false;
}

void mepml_rtf_finish_color(MepmlRtfCaptures *capture) {
    Str color = STR_INIT;
    if (capture->color_components.len) {
        str_push(&color, '#');
        str_append(&color, str_view(&capture->color_components));
    }
    strlist_push(&capture->colors, str_view(&color));
    str_clear(&capture->color_components);
    str_free(&color);
}

static StrView captured_name(StrView text) {
    while (text.len && space(text.ptr[0])) {
        ++text.ptr;
        --text.len;
    }
    while (text.len && space(text.ptr[text.len - 1])) --text.len;
    return text;
}

static void save_name(IntMap *names, int id, StrView text, bool lower) {
    if (text.len && text.ptr[text.len - 1] == ';') --text.len;
    Str *name = intmap_put(names, (uint64_t)id, NULL);
    str_set(name, captured_name(text));
    if (lower)
        for (size_t i = 0; i < name->len; ++i) name->ptr[i] = (char)tolower((unsigned char)name->ptr[i]);
}

void mepml_rtf_save_font(MepmlRtfCaptures *capture, int id) {
    const StrView text = captured_name(str_view(&capture->text));
    if (!text.len) return;
    save_name(&capture->fonts, id, text, false);
    str_clear(&capture->text);
}

void mepml_rtf_save_style(MepmlRtfCaptures *capture, int id) {
    const StrView text = captured_name(str_view(&capture->text));
    if (!text.len) return;
    save_name(&capture->styles, id, text, true);
    str_clear(&capture->text);
}

StrView mepml_rtf_style(const MepmlRtfCaptures *capture, int id) {
    const Str *name = intmap_get(&capture->styles, (uint64_t)id);
    return name ? str_view(name) : sv_make(NULL, 0);
}

static bool monospace_font(StrView name) {
    static const char *const mono[] = {"courier", "mono", "consolas"};
    for (size_t i = 0; i < sizeof(mono) / sizeof(mono[0]); ++i) {
        const StrView needle = sv_from_cstr(mono[i]);
        if (needle.len > name.len) continue;
        for (size_t j = 0; j <= name.len - needle.len; ++j)
            if (sv_eq_ignore_ascii_case(sv_sub(name, j, needle.len), needle)) return true;
    }
    return false;
}

MepmlImportRun mepml_rtf_text_run(const MepmlRtfState *state, const MepmlRtfCaptures *capture,
                                  StrView text, Str *size) {
    MepmlImportRun run = {.text = text};
    const MepmlRtfGroup group = capture->current.group;
    const StrView style = mepml_rtf_style(capture, group.character_style);
    if (sv_eq_cstr(style, "math")) {
        run.kind = MEPML_IMPORT_MATH;
        return run;
    }
    if (sv_eq_cstr(style, "verbatim char")) {
        run.kind = MEPML_IMPORT_CODE;
        return run;
    }
    run.markers = group.markers;
    if (group.color > 0 && (size_t)group.color < capture->colors.len) {
        const StrView color = str_view(&capture->colors.items[group.color]);
        if (!sv_eq_cstr(color, "#000000")) run.color = color;
    }
    if (group.font) {
        const Str *font = intmap_get(&capture->fonts, (uint64_t)group.font);
        if (font) {
            const StrView name = str_view(font);
            if (monospace_font(name)) run.markers |= MEPML_MARK_MONO;
            else run.font = name;
        }
    }
    if (group.size != state->default_size && group.size > 0) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%g", group.size / 2.0);
        str_set(size, sv_from_cstr(buf));
        run.size = str_view(size);
    }
    run.link = str_view(&capture->current.link);
    if (run.link.len) {
        run.markers &= ~(unsigned)MEPML_MARK_UNDERLINE;
        if (sv_eq_cstr(run.color, "#1a5fb4") || sv_eq_cstr(run.color, "#0000ff") || sv_eq_cstr(run.color, "#0563c1"))
            run.color = sv_make(NULL, 0);
    }
    if (sv_starts_with(style, SV_LIT("mep class "))) {
        const StrView name = sv_sub(style, 10, style.len - 10);
        if (mepml_is_box_kind_name(name)) run.class_name = name;
    }
    return run;
}

void mepml_rtf_runs_free(MepmlRtfRuns *runs) {
    for (size_t i = 0; i < runs->len; ++i) {
        MepmlRtfRun *run = &runs->items[i];
        str_free(&run->text);
        str_free(&run->link);
        str_free(&run->class_name);
        str_free(&run->size);
        str_free(&run->font);
        str_free(&run->color);
    }
    array_free(runs);
}

static void free_row(MepmlRtfRow *row) {
    for (size_t i = 0; i < row->len; ++i) mepml_rtf_runs_free(&row->items[i]);
    array_free(row);
}

static bool same_run(const MepmlRtfRun *previous, MepmlImportRun current) {
    if (previous->kind != current.kind) return false;
    if (current.kind != MEPML_IMPORT_TEXT) return true;
    return previous->markers == current.markers &&
           sv_eq(str_view(&previous->link), current.link) &&
           sv_eq(str_view(&previous->class_name), current.class_name) &&
           sv_eq(str_view(&previous->size), current.size) &&
           sv_eq(str_view(&previous->font), current.font) &&
           sv_eq(str_view(&previous->color), current.color);
}

void mepml_rtf_append_run(MepmlRtfContent *content, MepmlImportRun run, bool merge) {
    MepmlRtfRuns *paragraph = &content->paragraph;
    if (merge && paragraph->len && same_run(&array_last(paragraph), run)) {
        str_append(&array_last(paragraph).text, run.text);
        return;
    }
    MepmlRtfRun owned = {
        run.kind, run.markers, str_from(run.text), str_from(run.link), str_from(run.class_name),
        str_from(run.size), str_from(run.font), str_from(run.color)
    };
    array_push(paragraph, owned);
}

MepmlRtfRuns mepml_rtf_take_paragraph(MepmlRtfContent *content) {
    const MepmlRtfRuns runs = content->paragraph;
    content->paragraph = (MepmlRtfRuns){0};
    return runs;
}

void mepml_rtf_begin_footnote(MepmlRtfContent *content) {
    const MepmlRtfRuns runs = mepml_rtf_take_paragraph(content);
    array_push(&content->saved, runs);
}

MepmlRtfRuns mepml_rtf_end_footnote(MepmlRtfContent *content) {
    const MepmlRtfRuns footnote = mepml_rtf_take_paragraph(content);
    if (content->saved.len) content->paragraph = array_pop(&content->saved);
    return footnote;
}

void mepml_rtf_end_cell(MepmlRtfContent *content, int alignment) {
    const size_t column = content->row.len;
    if (content->alignments.len <= column) array_push(&content->alignments, 0);
    if (alignment) content->alignments.items[column] = alignment;
    const MepmlRtfRuns runs = mepml_rtf_take_paragraph(content);
    array_push(&content->row, runs);
}

static void append_row(MepmlRtfContent *content) {
    array_push(&content->rows, content->row);
    content->row = (MepmlRtfRow){0};
}

void mepml_rtf_end_row(MepmlRtfContent *content, bool header) {
    append_row(content);
    mepml_rtf_runs_free(&content->paragraph);
    if (header && content->rows.len == (size_t)(content->header_rows + 1)) ++content->header_rows;
}

void mepml_rtf_finish_table(MepmlRtfContent *content) {
    if (content->row.len) append_row(content);
    // A header row's bold belongs to its role rather than the cell contents.
    for (size_t i = 0; i < content->rows.len && i < (size_t)content->header_rows; ++i) {
        const MepmlRtfRow *row = &content->rows.items[i];
        for (size_t j = 0; j < row->len; ++j) {
            MepmlRtfRuns *cell = &row->items[j];
            for (size_t k = 0; k < cell->len; ++k) cell->items[k].markers &= ~(unsigned)MEPML_MARK_BOLD;
        }
    }
}

void mepml_rtf_clear_table(MepmlRtfContent *content) {
    free_row(&content->row);
    for (size_t i = 0; i < content->rows.len; ++i) free_row(&content->rows.items[i]);
    array_free(&content->rows);
    array_free(&content->alignments);
    content->header_rows = 0;
}

void mepml_rtf_content_free(MepmlRtfContent *content) {
    mepml_rtf_runs_free(&content->paragraph);
    free_row(&content->saved);
    mepml_rtf_clear_table(content);
}

void mepml_rtf_strip_uniform(MepmlRtfRuns *runs) {
    const MepmlRtfRun *first = NULL;
    unsigned markers = MEPML_MARK_BOLD | MEPML_MARK_ITALIC | MEPML_MARK_MONO;
    bool size = true, color = true, font = true;
    for (size_t i = 0; i < runs->len; ++i) {
        const MepmlRtfRun *run = &runs->items[i];
        if (run->kind != MEPML_IMPORT_TEXT || !captured_name(str_view(&run->text)).len) continue;
        if (!first) first = run;
        markers &= run->markers;
        size = size && sv_eq(str_view(&first->size), str_view(&run->size));
        color = color && sv_eq(str_view(&first->color), str_view(&run->color));
        font = font && sv_eq(str_view(&first->font), str_view(&run->font));
    }
    if (!first) return;
    for (size_t i = 0; i < runs->len; ++i) {
        MepmlRtfRun *run = &runs->items[i];
        run->markers &= ~markers;
        if (size) str_clear(&run->size);
        if (color) str_clear(&run->color);
        if (font) str_clear(&run->font);
    }
}

static void plain_runs(const MepmlRtfRuns *runs, Str *plain) {
    for (size_t i = 0; i < runs->len; ++i) {
        const MepmlRtfRun *run = &runs->items[i];
        str_append(plain, run->kind == MEPML_IMPORT_BREAK ? SV_LIT("\n") : str_view(&run->text));
    }
}

MepmlRtfParagraph mepml_rtf_prepare_paragraph(MepmlRtfState *state, const MepmlRtfCaptures *capture,
                                             MepmlRtfRuns *runs, StrView list_text, bool has_images) {
    MepmlRtfParagraph paragraph = {0};
    paragraph.kind = mepml_rtf_paragraph_kind(mepml_rtf_style(capture, state->style), state->outline, &paragraph.level);
    Str plain = STR_INIT;
    plain_runs(runs, &plain);
    const bool empty = !captured_name(str_view(&plain)).len;
    const StrView marker = captured_name(list_text);
    bool inferred_marker = false;

    // Without list tables, infer a marker only in a hanging body paragraph.
    if (!marker.len && state->first_indent < 0 && paragraph.kind == RTF_BODY &&
        runs->len && runs->items[0].kind == MEPML_IMPORT_TEXT) {
        Str *first = &runs->items[0].text;
        const size_t length = mepml_rtf_list_marker(str_view(first));
        if (length) {
            paragraph.ordered = digit(first->ptr[0]);
            const int level = state->left_indent / 360 - 1;
            state->list_level = level > 0 ? level : 0;
            str_erase(first, 0, length);
            inferred_marker = true;
            str_clear(&plain);
            plain_runs(runs, &plain);
        }
    }
    if ((marker.len || inferred_marker) && !empty) {
        paragraph.list_item = true;
        if (marker.len) paragraph.ordered = digit(marker.ptr[0]);
        paragraph.indent = 2 * state->list_level;
        str_free(&plain);
        return paragraph;
    }

    if (paragraph.kind == RTF_BODY && !marker.len && !inferred_marker && !empty) {
        bool mono = true;
        for (size_t i = 0; i < runs->len; ++i) {
            const MepmlRtfRun *run = &runs->items[i];
            if (run->kind == MEPML_IMPORT_TEXT && captured_name(str_view(&run->text)).len &&
                !(run->markers & MEPML_MARK_MONO)) mono = false;
        }
        if (mono) paragraph.kind = RTF_CODE;
    }
    paragraph.rule = (state->border && empty && !has_images) || mepml_rtf_text_rule(captured_name(str_view(&plain)));
    str_free(&plain);
    if (paragraph.rule) return paragraph;

    paragraph.gray = runs->len != 0;
    for (size_t i = 0; i < runs->len; ++i) {
        const MepmlRtfRun *run = &runs->items[i];
        if (run->kind == MEPML_IMPORT_TEXT && !sv_eq_cstr(str_view(&run->color), "#555555")) paragraph.gray = false;
    }
    if (paragraph.kind != RTF_BODY) mepml_rtf_strip_uniform(runs);
    if (paragraph.kind == RTF_CODE)
        for (size_t i = 0; i < runs->len; ++i) str_clear(&runs->items[i].color);
    return paragraph;
}

void mepml_rtf_images_free(MepmlRtfImages *images) {
    for (size_t i = 0; i < images->len; ++i) {
        str_free(&images->items[i].path);
        str_free(&images->items[i].alt);
    }
    array_free(images);
}

void mepml_rtf_add_image(MepmlRtfState *state, MepmlRtfCaptures *capture, StrView path, StrView alt) {
    const MepmlRtfImage image = {str_from(path), str_from(alt), state->next_result};
    array_push(&capture->images, image);
    state->next_result = false;
}

void mepml_rtf_clear_picture(MepmlRtfCaptures *capture) {
    str_clear(&capture->picture_hex);
    str_clear(&capture->picture_extension);
    str_clear(&capture->picture_alt);
}

MepmlRtfGroupAction mepml_rtf_end_group(MepmlRtfState *state, MepmlRtfCaptures *capture) {
    const MepmlRtfDestination ending = mepml_rtf_close_group(capture);
    const MepmlRtfDestination parent = capture->current.group.dest;
    const StrView text = str_view(&capture->text);
    switch (ending) {
        case RTF_FONT_TABLE:
            mepml_rtf_save_font(capture, state->font_definition);
            break;
        case RTF_STYLES:
            if (parent == RTF_STYLES) mepml_rtf_save_style(capture, state->style_definition);
            break;
        case RTF_TITLE:
            if (capture->include_alt && parent != RTF_TITLE) {
                if (capture->images.len) str_set(&array_last(&capture->images).alt, captured_name(text));
                capture->include_alt = false;
            } else {
                str_set(&capture->title, captured_name(text));
            }
            break;
        case RTF_BOOKMARK:
            if (parent != RTF_BOOKMARK) strlist_push(&capture->bookmarks, captured_name(text));
            break;
        case RTF_PROPERTY_NAME:
            if (parent != RTF_PROPERTY_NAME) str_set(&capture->property_name, captured_name(text));
            break;
        case RTF_STATIC_VALUE:
            if (parent != RTF_STATIC_VALUE) return RTF_GROUP_PROPERTY;
            break;
        case RTF_PROPERTY_KEY:
            if (parent != RTF_PROPERTY_KEY) str_set(&capture->property_key, captured_name(text));
            break;
        case RTF_PROPERTY_VALUE:
            if (parent != RTF_PROPERTY_VALUE && sv_eq_cstr(str_view(&capture->property_key), "wzDescription"))
                str_set(&capture->picture_alt, text);
            break;
        case RTF_PICTURE:
            if (parent != RTF_PICTURE) return RTF_GROUP_PICTURE;
            break;
        case RTF_FOOTNOTE:
            if (parent != RTF_FOOTNOTE) return RTF_GROUP_FOOTNOTE;
            break;
        default: break;
    }
    return RTF_GROUP_NONE;
}

void mepml_rtf_start_field(MepmlRtfState *state, MepmlRtfCaptures *capture, MepmlRtfContent *content) {
    const MepmlRtfField field = mepml_rtf_field(str_view(&capture->instruction));
    switch (field.kind) {
        case RTF_FIELD_NONE: break;
        case RTF_FIELD_IMAGE:
            str_clear(&capture->picture_alt);
            mepml_rtf_add_image(state, capture, field.target, sv_make(NULL, 0));
            capture->include_alt = true;
            capture->current.group.dest = RTF_TITLE;
            str_clear(&capture->text);
            break;
        case RTF_FIELD_LINK:
            str_set(&capture->current.link, field.anchor ? SV_LIT("#") : SV_LIT(""));
            str_append(&capture->current.link, field.target);
            break;
        case RTF_FIELD_CITE:
        case RTF_FIELD_CITE_P:
            mepml_rtf_append_run(content, (MepmlImportRun){
                .kind = field.kind == RTF_FIELD_CITE_P ? MEPML_IMPORT_CITE_P : MEPML_IMPORT_CITE,
                .text = field.target
            }, false);
            capture->current.group.dest = RTF_SKIP;
            break;
    }
}

typedef struct RtfImport {
    MepmlRtfState state;
    MepmlRtfCaptures capture;
    MepmlRtfContent content;
    MepmlOfficeAssembly assembly;
    MepmlImportOutput output;
    StrMap properties;
    StrView media_dir, relative_media_dir;
    int media_count;
    bool saw_title;
} RtfImport;

typedef ARRAY(MepmlImportRun) RunViews;

static void run_views(const MepmlRtfRuns *runs, RunViews *views) {
    for (size_t i = 0; i < runs->len; ++i) {
        const MepmlRtfRun *owned = &runs->items[i];
        const MepmlImportRun run = {
            .kind = owned->kind, .markers = owned->markers, .text = str_view(&owned->text),
            .link = str_view(&owned->link), .class_name = str_view(&owned->class_name),
            .size = str_view(&owned->size), .font = str_view(&owned->font), .color = str_view(&owned->color)
        };
        array_push(views, run);
    }
}

static void flush_table(RtfImport *import) {
    MepmlRtfContent *content = &import->content;
    mepml_rtf_finish_table(content);
    if (!content->rows.len) return;
    typedef ARRAY(MepmlImportRunRow) Rows;
    typedef ARRAY(MepmlImportRunCell) Cells;
    typedef ARRAY(MepmlImportAlignment) Alignments;
    RunViews views = ARRAY_INIT;
    Rows rows = ARRAY_INIT;
    Cells cells = ARRAY_INIT;
    Alignments alignments = ARRAY_INIT;
    size_t cell_count = 0, run_count = 0;
    for (size_t i = 0; i < content->rows.len; ++i) {
        const MepmlRtfRow *row = &content->rows.items[i];
        cell_count += row->len;
        for (size_t j = 0; j < row->len; ++j) run_count += row->items[j].len;
    }
    if (cell_count) array_reserve(&cells, cell_count);
    if (run_count) array_reserve(&views, run_count);
    for (size_t i = 0; i < content->rows.len; ++i) {
        const MepmlRtfRow *row = &content->rows.items[i];
        const MepmlImportRunRow projected = {row->len ? cells.items + cells.len : NULL, row->len};
        array_push(&rows, projected);
        for (size_t j = 0; j < row->len; ++j) {
            const MepmlRtfRuns *runs = &row->items[j];
            const MepmlImportRunCell cell = {runs->len ? views.items + views.len : NULL, runs->len};
            array_push(&cells, cell);
            run_views(runs, &views);
        }
    }
    for (size_t i = 0; i < content->alignments.len; ++i)
        array_push(&alignments, (MepmlImportAlignment)content->alignments.items[i]);
    mepml_import_run_table(&import->assembly, &import->output, rows.items, rows.len, content->header_rows,
                           alignments.items, alignments.len, sv_make(NULL, 0));
    array_free(&alignments);
    array_free(&rows);
    array_free(&cells);
    array_free(&views);
    mepml_rtf_clear_table(content);
}

static MepmlOfficeParagraphKind office_kind(MepmlRtfParagraphKind kind) {
    switch (kind) {
        case RTF_BODY: return MEPML_OFFICE_BODY;
        case RTF_HEADING: return MEPML_OFFICE_HEADING;
        case RTF_STYLE_TITLE: return MEPML_OFFICE_TITLE;
        case RTF_SUBTITLE: return MEPML_OFFICE_SUBTITLE;
        case RTF_AUTHOR: return MEPML_OFFICE_AUTHOR;
        case RTF_DATE: return MEPML_OFFICE_DATE;
        case RTF_TOC_HEADING: return MEPML_OFFICE_TOC_HEADING;
        case RTF_TOC: return MEPML_OFFICE_TOC;
        case RTF_ABSTRACT_TITLE: return MEPML_OFFICE_ABSTRACT_TITLE;
        case RTF_ABSTRACT: return MEPML_OFFICE_ABSTRACT;
        case RTF_CODE: return MEPML_OFFICE_CODE;
        case RTF_QUOTE: return MEPML_OFFICE_QUOTE;
        case RTF_CAPTION: return MEPML_OFFICE_CAPTION;
        case RTF_BIBLIOGRAPHY: return MEPML_OFFICE_BIBLIOGRAPHY;
        case RTF_MATH_DISPLAY: return MEPML_OFFICE_MATH_DISPLAY;
    }
    return MEPML_OFFICE_BODY;
}

static void end_paragraph(RtfImport *import) {
    if (import->state.in_table) return;
    flush_table(import);
    MepmlRtfRuns runs = mepml_rtf_take_paragraph(&import->content);
    MepmlRtfCaptures *capture = &import->capture;
    const bool consumed = mepml_office_bookmarks(&import->assembly, &import->output, &import->properties, &capture->bookmarks);
    strlist_free(&capture->bookmarks);
    if (!consumed) {
        const MepmlRtfParagraph paragraph = mepml_rtf_prepare_paragraph(
            &import->state, capture, &runs, str_view(&capture->list_text), capture->images.len != 0);
        RunViews views = ARRAY_INIT;
        if (!paragraph.rule) run_views(&runs, &views);
        if (paragraph.list_item) {
            const MepmlImportListItem item = {
                .indent = paragraph.indent, .ordered = paragraph.ordered, .checkbox = -1,
                .number = mepml_office_list_number(&import->assembly, paragraph.indent, paragraph.ordered)
            };
            mepml_office_item(&import->assembly, &import->output, item, views.items, views.len);
        } else {
            const MepmlOfficeParagraphKind kind = paragraph.rule ? MEPML_OFFICE_RULE : office_kind(paragraph.kind);
            if (kind == MEPML_OFFICE_TITLE) import->saw_title = true;
            mepml_office_paragraph(&import->assembly, &import->output, kind, paragraph.level,
                                   views.items, views.len, paragraph.gray);
        }
        array_free(&views);
        Str alt = STR_INIT;
        for (size_t i = 0; i < capture->images.len; ++i) {
            const MepmlRtfImage *image = &capture->images.items[i];
            if (!image->path.len) continue;
            str_set(&alt, image->result ? SV_LIT("\x02" "result:") : sv_make(NULL, 0));
            str_append(&alt, str_view(&image->alt));
            mepml_office_image(&import->assembly, &import->output, str_view(&image->path), str_view(&alt));
        }
        str_free(&alt);
    }
    str_clear(&capture->list_text);
    mepml_rtf_images_free(&capture->images);
    mepml_rtf_runs_free(&runs);
}

static void import_text(void *context, StrView text) {
    RtfImport *import = context;
    if (!mepml_rtf_capture_text(&import->capture, text) || !text.len) return;
    Str size = STR_INIT;
    const MepmlImportRun run = mepml_rtf_text_run(&import->state, &import->capture, text, &size);
    mepml_rtf_append_run(&import->content, run, true);
    str_free(&size);
}

static void import_open(void *context, bool optional, StrView name) {
    RtfImport *import = context;
    mepml_rtf_open_group(&import->state, &import->capture, optional, name);
}

static void import_close(void *context) {
    RtfImport *import = context;
    MepmlRtfCaptures *capture = &import->capture;
    switch (mepml_rtf_end_group(&import->state, capture)) {
        case RTF_GROUP_NONE: break;
        case RTF_GROUP_PROPERTY:
            mepml_office_props_set(&import->properties, str_view(&capture->property_name), str_view(&capture->text));
            break;
        case RTF_GROUP_PICTURE: {
            Str decoded = STR_INIT, path = STR_INIT;
            mepml_rtf_decode_picture(str_view(&capture->picture_hex), &decoded);
            if (capture->picture_extension.len && decoded.len && import->media_dir.len) {
                mepml_office_save_media(import->media_dir, import->relative_media_dir, &import->media_count,
                                        str_view(&decoded), str_view(&capture->picture_extension), &path);
                mepml_rtf_add_image(&import->state, capture, str_view(&path), str_view(&capture->picture_alt));
            }
            mepml_rtf_clear_picture(capture);
            str_free(&path);
            str_free(&decoded);
            break;
        }
        case RTF_GROUP_FOOTNOTE: {
            MepmlRtfRuns runs = mepml_rtf_end_footnote(&import->content);
            mepml_rtf_strip_uniform(&runs);
            RunViews views = ARRAY_INIT;
            run_views(&runs, &views);
            Str text = STR_INIT;
            mepml_office_footnote(views.items, views.len, &text);
            mepml_rtf_append_run(&import->content, (MepmlImportRun){.kind = MEPML_IMPORT_FOOTNOTE, .text = str_view(&text)}, false);
            str_free(&text);
            array_free(&views);
            mepml_rtf_runs_free(&runs);
            break;
        }
    }
}

static void import_word(void *context, StrView word, bool has_param, int param) {
    RtfImport *import = context;
    MepmlRtfCaptures *capture = &import->capture;
    MepmlRtfContent *content = &import->content;
    const MepmlRtfControl action = mepml_rtf_control(&import->state, &capture->current.group, word,
                                                    has_param, param, content->saved.len != 0);
    switch (action.action) {
        case RTF_NO_ACTION: break;
        case RTF_PARAGRAPH: end_paragraph(import); break;
        case RTF_LINE: mepml_rtf_append_run(content, (MepmlImportRun){.kind = MEPML_IMPORT_BREAK}, false); break;
        case RTF_CELL: mepml_rtf_end_cell(content, import->state.alignment); break;
        case RTF_ROW: mepml_rtf_end_row(content, import->state.row_header); break;
        case RTF_TEXT: import_text(import, sv_from_cstr(action.text)); break;
        case RTF_COLOR_COMPONENT: str_appendf(&capture->color_components, "%02x", (unsigned)param & 255u); break;
        case RTF_CAPTURE_TEXT: str_clear(&capture->text); break;
        case RTF_CAPTURE_FOOTNOTE: mepml_rtf_begin_footnote(content); break;
        case RTF_CAPTURE_FIELD: str_clear(&capture->instruction); break;
        case RTF_FIELD_RESULT: mepml_rtf_start_field(&import->state, capture, content); break;
        case RTF_CAPTURE_LIST: str_clear(&capture->list_text); break;
        case RTF_CAPTURE_PICTURE: str_clear(&capture->picture_hex); break;
        case RTF_PICTURE_EXTENSION: str_set(&capture->picture_extension, sv_from_cstr(action.text)); break;
    }
}

static bool import_in_colors(void *context) {
    const RtfImport *import = context;
    return import->capture.current.group.dest == RTF_COLOR_TABLE;
}
static void import_finish_color(void *context) {
    RtfImport *import = context;
    mepml_rtf_finish_color(&import->capture);
}
static int import_unicode_count(void *context) {
    const RtfImport *import = context;
    return import->state.unicode_count;
}

void mepml_rtf_import(StrView source, StrView media_dir, StrView relative_media_dir, Str *out) {
    RtfImport import = {.state = mepml_rtf_state(), .media_dir = media_dir, .relative_media_dir = relative_media_dir};
    mepml_rtf_captures_init(&import.capture);
    mepml_office_props_init(&import.properties);
    const MepmlRtfReader reader = {
        &import, import_open, import_close, import_word, import_text, import_in_colors, import_finish_color, import_unicode_count
    };
    mepml_rtf_scan(source, &reader);
    import.state.in_table = false;
    end_paragraph(&import);
    flush_table(&import);
    if (!import.saw_title && import.capture.title.len) {
        Str title = str_from_cstr("//? Title: ");
        str_append(&title, str_view(&import.capture.title));
        mepml_import_add_metadata(&import.output, str_view(&title), true);
        str_free(&title);
    }
    mepml_office_props_apply(&import.properties, &import.output, &import.assembly.citations);
    mepml_office_finish(&import.assembly, &import.output);
    mepml_import_assemble(&import.output, out);
    mepml_import_output_free(&import.output);
    mepml_office_assembly_free(&import.assembly);
    mepml_office_props_free(&import.properties);
    mepml_rtf_captures_free(&import.capture);
    mepml_rtf_content_free(&import.content);
}
