#ifndef MEP_CAD_DOC_H
#define MEP_CAD_DOC_H

#include <stdbool.h>

#include "base/str.h"
#include "cad_feature.h"
#include "cad_sketch.h"

// The native document (plans/CAD_FEM_PLAN.md Part F.1).
//
// `.mepcad` is the only lossless format. Everything else mep reads or
// writes is an export of the *evaluated* body -- a STEP file carries the
// faces a feature tree produced but not the tree, so opening one and
// changing the extrude distance is not a thing that can be done. What
// makes this format the exception is that it stores the operations
// rather than their result: the sketches, the features, their numbers,
// and the persistent names their references are recorded under.
//
// WHAT IS NOT STORED IS THE POINT. There is no geometry in a `.mepcad`
// file -- no faces, no edges, no surfaces. Reading one gives back a
// feature tree that has not been evaluated; rebuilding it reproduces the
// body. That is a real claim about the kernel rather than a storage
// decision, and the test makes it the way it has to be made: build a
// part, save it, load it, rebuild, and compare the volume and the
// topology counts against the original.
//
// VERSIONED FROM DAY ONE, because the alternative is discovering on the
// day of the first change that there is no way to tell an old file from a
// new one. The version is the first thing written and the first thing
// checked, and a file from the future is refused by name rather than
// half-read.

// Bumped whenever the meaning of anything below changes. A reader
// accepts its own version and every older one it still knows how to
// read; it refuses anything newer.
#define CAD_DOCUMENT_VERSION 1

// Owns its strings and tree: cad_doc_free. Value semantics through
// cad_doc_init/_copy/_free.
typedef struct CadDoc {
    // Free-form, for the application: a part number, a title block, a
    // note. Stored verbatim and never interpreted here.
    Str title;
    Str notes;
    CadFeatureTree tree;
} CadDoc;

void cad_doc_init(CadDoc *doc);
void cad_doc_free(CadDoc *doc);
/** @brief A deep copy of `src` into `dst` (which is initialised here). */
void cad_doc_copy(CadDoc *dst, const CadDoc *src);

// Serialises to text, appended to `out`. Never fails: a document is a
// value, and everything in it is representable. Only the tree's features
// are written.
void cad_doc_write(const CadDoc *doc, Str *out);

// Reads it back into `out` (initialised; emptied first). Returns false
// with a message naming what was wrong -- the version, a missing field,
// an unknown kind. The features read before the one that was wrong are
// left in the tree.
bool cad_doc_read(StrView text, CadDoc *out, Str *error);

// The version a file claims, without reading the rest of it. Returns
// false if it is not a `.mepcad` document at all. Clears `error` first.
bool cad_doc_version(StrView text, int *out_version, Str *error);

// Sketches are written and read on their own as well, because they are
// worth exchanging on their own -- and because a sketch is the part of
// this that has ids referring to other ids, so testing it separately is
// what makes a failure in the whole document easy to place. The plane
// is the sketch's own. On a failed read `out` is untouched.
void cad_doc_write_sketch(const CadSketch *sketch, Str *out);
bool cad_doc_read_sketch(StrView text, CadSketch *out, Str *error);

#endif  // MEP_CAD_DOC_H
