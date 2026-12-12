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
#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// HEAD's structs, converted per call. The writers read a ModelCView; the
// IGES reader edits an owned copy of the model (Model::EditInC), since it
// builds p-curves over all of it.
#include <map>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace cad {

// --- Tessellated exports -------------------------------------------------

struct MeshExportOptions {
    TessellationOptions tessellation;
    std::string name = "mep";
    // STL is normally binary; the ASCII form is worth having because it
    // is the one you can look at when something is wrong.
    bool ascii_stl = false;
};

namespace exchange_detail {
template <class F>
bool Write(const Model &model, const std::vector<EntityId> &bodies, std::string *out, std::string *error,
           const MeshExportOptions &options, F write) {
    const ModelCView view(model);
    const CadMeshExportOptions o{tessellate_detail::ToC(options.tessellation), mepc::sv(options.name),
                                 options.ascii_stl};
    Str text = STR_INIT;
    Str e = STR_INIT;
    const bool ok = write(view.get(), bodies.data(), bodies.size(), &text, &e, &o);
    *out = mepc::take_std(text);
    *error = mepc::take_std(e);
    return ok;
}
}  // namespace exchange_detail

inline bool WriteStl(const Model &model, const std::vector<EntityId> &bodies, std::string *out, std::string *error,
                     const MeshExportOptions &options = {}) {
    return exchange_detail::Write(model, bodies, out, error, options, cad_write_stl);
}
inline bool WriteObj(const Model &model, const std::vector<EntityId> &bodies, std::string *out, std::string *error,
                     const MeshExportOptions &options = {}) {
    return exchange_detail::Write(model, bodies, out, error, options, cad_write_obj);
}
// glTF 2.0, as a single self-contained .gltf with the buffer inline as a
// base64 data URI. One file is worth more than the few percent a .glb
// would save.
inline bool WriteGltf(const Model &model, const std::vector<EntityId> &bodies, std::string *out, std::string *error,
                      const MeshExportOptions &options = {}) {
    return exchange_detail::Write(model, bodies, out, error, options, cad_write_gltf);
}

// Reading a mesh back, which is what makes the writers testable: a
// triangle count and a volume that match what went in is the only claim
// an exporter can make.
inline bool ReadStl(const std::string &text, TessellationMesh *out, std::string *error) {
    CadTessellationMesh m{};
    Str e = STR_INIT;
    const bool ok = cad_read_stl(mepc::sv(text), &m, &e);
    *out = TessellationMesh{};
    out->positions.reserve(m.positions.len);
    for (std::size_t i = 0; i < m.positions.len; ++i) out->positions.push_back(FromC(m.positions.items[i]));
    for (std::size_t i = 0; i < m.normals.len; ++i) out->normals.push_back(FromC(m.normals.items[i]));
    out->indices.assign(m.indices.items, m.indices.items + m.indices.len);
    out->triangle_face.assign(m.triangle_face.items, m.triangle_face.items + m.triangle_face.len);
    cad_tessellation_mesh_free(&m);
    *error = mepc::take_std(e);
    return ok;
}

// --- DXF, for 2D sketches -------------------------------------------------

// Writes a sketch's geometry as DXF entities in its own plane. Only the
// geometry: DXF has no way to say "these two lines are perpendicular",
// so the constraints do not survive and a round trip through it is a
// one-way trip out of the parametric world. `.mepcad` is the format that
// keeps them.
inline bool WriteDxf(const Sketch &sketch, std::string *out, std::string *error) {
    Str text = STR_INIT;
    Str e = STR_INIT;
    const bool ok = cad_write_dxf(sketch.c(), &text, &e);
    *out = mepc::take_std(text);
    *error = mepc::take_std(e);
    return ok;
}
// Reads LINE, CIRCLE, ARC, LWPOLYLINE and POLYLINE into a sketch on the
// given plane. Everything else is counted and named.
inline bool ReadDxf(const std::string &text, const SketchPlane &plane, Sketch *out,
                    std::vector<std::string> *unsupported, std::string *error) {
    *out = Sketch(plane);
    StrList u = STRLIST_INIT;
    Str e = STR_INIT;
    const bool ok = cad_read_dxf(mepc::sv(text), nullptr, out->c(), &u, &e);
    *unsupported = mepc::to_std(u);
    strlist_free(&u);
    *error = mepc::take_std(e);
    return ok;
}

// --- IGES ------------------------------------------------------------------

struct IgesReadReport {
    bool ok = false;
    std::string error;
    std::vector<EntityId> bodies;
    // IGES entity type numbers that were seen and not mapped, with counts.
    // Numbers rather than names because that is how the file says it and
    // how the specification is indexed.
    std::map<int, int> unsupported;
    std::vector<std::string> warnings;
};

// Reads the B-rep entities of an IGES file: type 186 (manifold solid),
// 514 (shell), 510 (face), 508 (loop), 504 (edge list), 502 (vertex
// list), and the geometry under them.
inline bool ReadIgesText(const std::string &text, Model *out, IgesReadReport *report) {
    CadIgesReadReport r;
    cad_iges_read_report_init(&r);
    const bool ok = out->EditInC([&](CadModel *m) { return cad_read_iges_text(mepc::sv(text), m, &r); });
    *report = IgesReadReport{};
    report->ok = r.ok;
    report->error = mepc::to_std(r.error);
    report->bodies.assign(r.bodies.items, r.bodies.items + r.bodies.len);
    for (std::size_t i = 0; i < r.unsupported.len; ++i) {
        report->unsupported[r.unsupported.items[i].type] = r.unsupported.items[i].count;
    }
    report->warnings = mepc::to_std(r.warnings);
    cad_iges_read_report_free(&r);
    return ok;
}

}  // namespace cad

#endif  // __cplusplus

#endif
