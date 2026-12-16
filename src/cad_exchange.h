#ifndef MEP_CAD_EXCHANGE_H
#define MEP_CAD_EXCHANGE_H

#include "cad_sketch.h"
#include "cad_tessellate.h"
#include "cad_topology.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// The rest of interchange (plans/CAD_FEM_PLAN.md Part F.4): IGES in, DXF
// both ways, and the tessellated exports.
//
// THE TESSELLATED FORMATS ARE ALL THE SAME FORMAT. STL, OBJ and glTF
// differ in how they spell a triangle and in nothing else that matters
// here, so they share Part B.5's mesh and each is a few dozen lines of
// writing it out. What is worth being careful about is what they lose:
// every one of them throws away the faces, the surfaces and the
// topology, and keeps an approximation whose accuracy is whatever chord
// tolerance it was given. They are for looking at and for printing, and
// the header says so because it is the sort of thing that gets forgotten
// between writing an exporter and using one.
//
// IGES IS READ AND NOT WRITTEN, deliberately. It is still common in
// supply chains, so files arrive; nothing is improved by sending one
// back out when STEP exists and says the same things better.

// --- Tessellated exports -------------------------------------------------

typedef struct CadMeshExportOptions {
    CadTessellationOptions tessellation;
    StrView name;  // the C++ default is "mep"
    // STL is normally binary; the ASCII form is worth having because it
    // is the one you can look at when something is wrong.
    bool ascii_stl;
} CadMeshExportOptions;

// `out` and `error` are replaced (the error is cleared on success).
bool cad_write_stl(const CadModel *model, const CadEntityId *bodies, size_t body_count, Str *out, Str *error,
                   const CadMeshExportOptions *options);
bool cad_write_obj(const CadModel *model, const CadEntityId *bodies, size_t body_count, Str *out, Str *error,
                   const CadMeshExportOptions *options);
// glTF 2.0, as a single self-contained .gltf with the buffer inline as a
// base64 data URI. One file is worth more than the few percent a .glb
// would save.
bool cad_write_gltf(const CadModel *model, const CadEntityId *bodies, size_t body_count, Str *out, Str *error,
                    const CadMeshExportOptions *options);

// Reading a mesh back, which is what makes the writers testable: a
// triangle count and a volume that match what went in is the only claim
// an exporter can make. `out` is emptied first (and freed: it must be
// initialised); on failure it keeps what was read before the problem.
bool cad_read_stl(StrView text, CadTessellationMesh *out, Str *error);

// --- DXF, for 2D sketches -------------------------------------------------

// Writes a sketch's geometry as DXF entities in its own plane. Only the
// geometry: DXF has no way to say "these two lines are perpendicular",
// so the constraints do not survive and a round trip through it is a
// one-way trip out of the parametric world. `.mepcad` is the format that
// keeps them.
bool cad_write_dxf(const CadSketch *sketch, Str *out, Str *error);
// Reads LINE, CIRCLE, ARC, LWPOLYLINE and POLYLINE into a sketch on the
// given plane (NULL: the default one). Everything else is counted and
// named. `out` (an initialised sketch) is replaced by a fresh one first,
// and `unsupported` is emptied.
bool cad_read_dxf(StrView text, const CadSketchPlane *plane, CadSketch *out, StrList *unsupported, Str *error);

// --- IGES ------------------------------------------------------------------

typedef struct CadIgesUnsupported {
    int type;
    int count;
} CadIgesUnsupported;

typedef struct CadIgesReadReport {
    bool ok;
    Str error;
    CadEntityIds bodies;
    // IGES entity type numbers that were seen and not mapped, with counts,
    // in ascending type order. Numbers rather than names because that is
    // how the file says it and how the specification is indexed.
    struct {
        CadIgesUnsupported *items;
        size_t len, cap;
    } unsupported;
    StrList warnings;
} CadIgesReadReport;

void cad_iges_read_report_init(CadIgesReadReport *report);
void cad_iges_read_report_free(CadIgesReadReport *report);

// Reads the B-rep entities of an IGES file: type 186 (manifold solid),
// 514 (shell), 510 (face), 508 (loop), 504 (edge list), 502 (vertex
// list), and the geometry under them. The report (initialised) is reset
// first. `out` must own its p-curve table (p-curves are built over the
// whole model at the end).
bool cad_read_iges_text(StrView text, CadModel *out, CadIgesReadReport *report);

#endif
