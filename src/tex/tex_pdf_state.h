#ifndef MEP_TEX_PDF_STATE_H
#define MEP_TEX_PDF_STATE_H

// What mep-tex keeps about the PDF it is making, beside TeX's own memory:
// the objects pdfTeX's primitives create (\pdfobj, \pdfxform, \pdfximage,
// annotations, links, destinations, outlines), the data of the whatsit
// nodes that refer to them, and the document-level strings (\pdfinfo,
// \pdfcatalog ...). Object numbers are the PDF's own and are given out
// when an object is created, because documents use them at once
// (`\the\pdflastobj\space 0 R` in a literal).
//
// Maps are base/map.h's; each one's comment gives its value type. Where
// the C++ had an ordered std::map, the code that walks it sorts the keys
// (the same order); the hash maps were never walked.

#include <stdbool.h>
#include <stdint.h>

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TexPdfContent TexPdfContent;  // a content stream being made (tex_pdf_out.c)

typedef enum TexPdfObjectKind {
    TEX_PDF_OBJ_RAW,
    TEX_PDF_OBJ_STREAM,
    TEX_PDF_OBJ_XFORM,
    TEX_PDF_OBJ_XIMAGE,
    TEX_PDF_OBJ_ANNOT,
    TEX_PDF_OBJ_LINK,
    TEX_PDF_OBJ_DEST,
    TEX_PDF_OBJ_THREAD,
    TEX_PDF_OBJ_OUTLINE,
    TEX_PDF_OBJ_PAGE,
    TEX_PDF_OBJ_FONT,
    TEX_PDF_OBJ_OTHER
} TexPdfObjectKind;

typedef struct TexPdfObject {
    TexPdfObjectKind kind;
    int32_t num;          // the PDF object number
    bool reserved;        // \pdfobj reserveobjnum: number given, no content yet
    bool written;         // already in the output file
    bool referenced;      // \pdfrefobj'd (a non-immediate object is written only then)
    bool immediate;
    Str content;          // the object's text, or a stream's data
    Str attr;             // a stream's or form's extra dictionary entries
    Str resources;        // a form's \pdfxform resources
    bool from_file;       // \pdfobj file: content names a file to read
    // forms and images
    int32_t box;          // \pdfxform: the box (in TeX's memory) holding the form
    int32_t width, height, depth;  // scaled points
    Str file;             // \pdfximage: the file
    int32_t page;         // \pdfximage page n (1 when made)
    int32_t pages;        // pages in that file (1 when made)
    int32_t colordepth;
    bool image_ok;        // the image file was read
    int32_t bbox[4];
} TexPdfObject;

/** @brief A new object's fields: zero, but page = pages = 1. */
void tex_pdf_object_init(TexPdfObject *o);
void tex_pdf_object_free(TexPdfObject *o);

// One pdfTeX whatsit's data (the node holds its index, mem[p+4]).
typedef struct TexPdfNode {
    bool used;
    int32_t mode;          // literal: 0 origin, 1 page, 2 direct, 3 raw; colorstack: command
    bool shipout;          // \pdfliteral shipout: expanded when shipped
    int32_t obj;           // the object this node refers to or makes
    int32_t stack;         // \pdfcolorstack's stack
    Str text;              // an action spec, a destination name ...
    int32_t num;           // a destination number, a thread id ...
    bool named;            // destination/thread given by name
    int32_t dest_type;     // xyz, fit, fith, fitv, fitb, fitbh, fitbv, fitr
    int32_t zoom;          // xyz zoom (0 = none)
} TexPdfNode;

typedef struct TexPdfColorStack {
    bool page_start;       // `page`: its current value is set again at the start of each page
    bool direct;
    StrList stack;
    Str initial;
} TexPdfColorStack;

typedef struct TexPdfOutline {
    Str title;
    Str attr;
    Str action;
    int32_t count;
    int32_t obj;
} TexPdfOutline;

// A font as the PDF has it: one per TFM name (every size of cmr10 shares
// one), with the characters used anywhere in the document.
typedef struct TexPdfFont {
    Str tfm;               // the TFM name: the map file's key
    int32_t obj;           // the /Font dictionary
    int32_t res;           // its resource name is /F<res>
    int32_t tex_font;      // a TeX font with this TFM (for widths and parameters)
    bool used[256];
} TexPdfFont;

// One line of a map file (pdftex.map): which Type 1 file draws a TFM.
typedef struct TexPdfMapEntry {
    Str tfm, ps_name, font_file, enc_file;
    double slant, extend;  // extend is 1 when made
    bool embed;            // true when made
} TexPdfMapEntry;

void tex_pdf_map_entry_init(TexPdfMapEntry *m);
void tex_pdf_map_entry_free(TexPdfMapEntry *m);

// A virtual font (.vf): each character is a packet of DVI commands that
// draws it from other fonts (its local fonts, loaded as TeX fonts).
typedef struct TexPdfVirtualFont {
    IntMap fonts;          // local font number -> TeX font (int32_t)
    int32_t first;         // the font a packet starts in (-1 when made)
    IntMap packets;        // by character code -> Str
} TexPdfVirtualFont;

// A link begun by \pdfstartlink and not yet ended. A link of running
// width still open at the end of its line goes on in the next box at the
// same nesting level (the paragraph's next line, the page's foot, the next
// page ...) as another annotation: pdfTeX's link stack.
typedef struct TexPdfLink {
    int32_t level;         // the box nesting it began at
    int32_t width, height, depth;  // \pdfstartlink's (null_flag: running)
    Str head, tail;        // the annotation around its /Rect (the node goes with its page)
    int32_t obj;           // this part's annotation
    int32_t h, v, box;     // where this part begins, in which box
    bool open;             // a part is being drawn
} TexPdfLink;

typedef struct TexPdfMatch {
    int32_t pos;           // -1: the group did not match
    Str text;
} TexPdfMatch;

typedef struct TexPdfFontExpand {
    int32_t stretch, shrink, step;
} TexPdfFontExpand;

typedef struct TexPdfStream {
    Str dict;              // dictionary entries
    Str data;
} TexPdfStream;

typedef ARRAY(TexPdfObject) TexPdfObjectArray;
typedef ARRAY(TexPdfNode) TexPdfNodeArray;
typedef ARRAY(int32_t) TexInt32Array;
typedef ARRAY(int64_t) TexInt64Array;
typedef ARRAY(TexPdfLink) TexPdfLinkArray;
typedef ARRAY(TexPdfVirtualFont) TexPdfVirtualFontArray;
typedef ARRAY(TexPdfOutline) TexPdfOutlineArray;
typedef ARRAY(TexPdfColorStack) TexPdfColorStackArray;
typedef ARRAY(TexPdfMatch) TexPdfMatchArray;
typedef ARRAY(TexPdfFont) TexPdfFontArray;

typedef struct TexPdfState {
    int32_t next_obj;                        // the next PDF object number to give out (1 when made)
    TexPdfObjectArray objects;               // by object number (index 0 unused)
    TexPdfNodeArray nodes;                   // whatsit data
    TexInt32Array free_nodes;
    TexPdfLinkArray page_links;              // links open across lines and pages
    IntMap vf_of_font;                       // TeX font -> index in vfs, or -1: not virtual (int32_t)
    TexPdfVirtualFontArray vfs;
    int32_t vf_depth;                        // virtual characters being drawn, one inside another
    int32_t last_obj, last_xform, last_ximage, last_ximage_pages, last_annot, last_link;
    int32_t last_ximage_colordepth, retval;
    int32_t last_x_pos, last_y_pos;
    Str info, catalog, names, trailer, trailer_id, catalog_openaction;
    TexPdfOutlineArray outlines;
    StrList map_lines;                       // \pdfmapline / \pdfmapfile, in order
    TexPdfColorStackArray colorstacks;       // stack 0 is pdfTeX's own: \pdfcolorstack 0 is always there
    StrMap glyph_to_unicode;                 // -> Str
    // \pdfmatch
    TexPdfMatchArray matches;
    // timer and random numbers
    double timer_start;
    uint64_t random_seed;
    uint64_t random_state;
    bool random_init;
    // font expansion: \pdffontexpand's limits by font, and the expanded
    // copies of fonts made for lines (tex_microtype.c)
    IntMap font_expand;                      // font -> TexPdfFontExpand
    TexPdfFontExpand expand_last;            // the limits of the font last measured
    IntMap expanded_fonts;                   // (font << 32 | (uint32_t)expansion) -> its copy (int32_t)
    IntMap expanded_of;                      // copy -> (font << 32 | (uint32_t)expansion) (uint64_t)
    IntMap font_copy_of;                     // \letterspacefont, \pdfcopyfont -> the font copied (int32_t)
    IntMap letterspace;                      // the width a letterspaced font adds, in sp (int32_t)
    // font character codes (\lpcode ...), by (code, font, char)
    IntMap font_char_codes;                  // int64_t key -> int32_t
    IntMap font_attrs;                       // font -> Str
    // page objects, by page number, made on demand by \pdfpageref
    IntMap page_objs;                        // -> int32_t

    // The file being written (tex_pdf_out.c): all of it is kept in
    // memory and written out when the job ends.
    bool started;                            // the header is out: this job makes a PDF
    Str out;
    TexInt64Array offsets;                   // by object number; -1 = not written
    int32_t total_pages;
    int32_t pages_obj;                       // the page tree's root
    TexInt32Array page_list;                 // page objects, in order
    StrMap font_by_tfm;                      // TFM name -> index in fonts (int32_t)
    TexPdfFontArray fonts;
    bool map_loaded;
    StrMap map;                              // -> TexPdfMapEntry
    // destinations: by name and by number (\pdfdest num n)
    StrMap named_dests;                      // -> int32_t (written in name order)
    IntMap num_dests;                        // -> int32_t
    // dvipdfmx's pdf: specials (\special{pdf:obj @name ...}): named objects,
    // their bodies (written at the end, when every @name has a number),
    // and what `put` adds to the catalog and the document information
    StrMap special_names;                    // -> int32_t
    IntMap special_objs;                     // obj -> Str (written in object order)
    IntMap special_streams;                  // obj -> TexPdfStream (written in object order)
    int32_t catalog_obj;
    Str catalog_extra, info_extra;
    bool warned_special;
} TexPdfState;

/** @brief The state a job starts with (colour stack 0, object numbers from 1). */
void tex_pdf_state_init(TexPdfState *s);
void tex_pdf_state_free(TexPdfState *s);

#ifdef __cplusplus
}
#endif

#endif
