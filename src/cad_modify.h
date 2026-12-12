#ifndef MEP_CAD_MODIFY_H
#define MEP_CAD_MODIFY_H

#include "cad_math.h"
#include "cad_surface.h"
#include "cad_topology.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Direct modelling on a finished body (plans/CAD_FEM_PLAN.md Part E.4):
// offset, draft, shell and thicken.
//
// THESE ARE ONE OPERATION WEARING FOUR HATS, and noticing that is what
// makes them small. Each of them changes what surface some faces lie on
// and changes nothing about how the body is connected. Offsetting moves
// every face along its own normal; drafting tilts the faces you name
// about a neutral plane; shelling offsets the faces you keep inwards and
// leaves the ones you remove where they are. In all three the vertices
// and edges then have to be worked out again -- a corner is wherever its
// three faces now meet -- but which face touches which, and in what
// order, is exactly as it was.
//
// So there is one routine underneath, RebuildOnSurfaces, and the three
// operations are three ways of deciding what the new surfaces should be.
// That is worth stating because the alternative, which is what a modeller
// reaches for when it has a boolean and is pleased with it, is to build
// the offset body separately and subtract. Part E.3 records at length
// what happens when a local edit is done as a boolean: the two bodies
// touch along whole faces, which is precisely the case the boolean does
// not handle.
//
// WHAT IS HANDLED, precisely: bodies whose every face is a plane, and
// whose every vertex has exactly three faces meeting at it. That is
// every prism, every polyhedron, and everything Parts E.1 and E.2 build
// from a polygonal profile. Curved faces are refused by name, because a
// curved face needs the new edge curves to come from intersecting the
// new surfaces rather than from joining the new corners -- a table of
// surface-pair cases that belongs with Part C's intersector and is not a
// tolerance away from this.
//
// SELF-INTERSECTION IS REPORTED, NOT RESOLVED. Offset a box inwards by
// more than half its thickness and there is no answer to give: the walls
// pass through each other. The test for it is cheap and exact -- an edge
// whose direction reversed is an edge whose two ends swapped over, which
// is what a feature being consumed looks like from here -- and a
// refusal naming that edge is worth far more than a body that validates
// and is wrong.
#ifdef __cplusplus
extern "C" {
#endif

typedef struct CadModifyOptions {
    CadTolerance tolerance;
} CadModifyOptions;

// One face's replacement surface. The surface's parameter domain is
// ignored and recomputed from where the face's corners end up, so a
// caller building one of these need only get its position right.
typedef struct CadFaceSurface {
    CadEntityId face;
    const CadSurface *surface;  // borrowed; NULL is not a plane
} CadFaceSurface;

// Each operation builds into `out`, an owned model it first empties
// (cad_model_free + cad_model_init) together with setting `*out_body`
// to CAD_NO_ENTITY -- except OffsetBody and DraftFaces when they refuse
// before getting that far, which leave both untouched. `error` is
// cleared first and replaced on failure.

// Re-solves `body` against replacement surfaces, keeping its topology.
// Faces not named in `replacements` keep the surface they had.
bool cad_rebuild_on_surfaces(const CadModel *model, CadEntityId body, const CadFaceSurface *replacements,
                             size_t replacement_count, const CadModifyOptions *options, CadModel *out,
                             CadEntityId *out_body, Str *error);

// Moves every face along its own outward normal. A positive distance
// grows the body, a negative one shrinks it.
bool cad_offset_body(const CadModel *model, CadEntityId body, double distance, const CadModifyOptions *options,
                     CadModel *out, CadEntityId *out_body, Str *error);

// Tilts each named face by `angle` about the line where it meets the
// neutral plane, which is what a moulded part needs in order to come out
// of its mould. A positive angle leans the face so that the body narrows
// in the direction the neutral plane's normal points -- the pull
// direction -- which is the sign convention every mould tool uses and
// the only one that makes "two degrees of draft" mean one thing.
bool cad_draft_faces(const CadModel *model, CadEntityId body, const CadEntityId *faces, size_t face_count,
                     CadVec3 neutral_point, CadVec3 pull_direction, double angle, const CadModifyOptions *options,
                     CadModel *out, CadEntityId *out_body, Str *error);

// Hollows the body out to a wall of `thickness`, opening it at each face
// in `open_faces`.
//
// WITH NO FACES OPENED this is thicken: a closed cavity inside the body,
// carried as an inner shell, which is what a sealed hollow part is.
//
// WITH FACES OPENED the cavity reaches the surface there, and what is
// left on that face is a rim of exactly `thickness` -- the face with the
// cavity's mouth as a hole in it. Getting that right is the whole
// difference between shelling a box and merely putting a smaller box
// inside it: the cavity is *not* the body offset inwards, because it
// must run all the way out to the opened face rather than stopping a
// wall's thickness short of it.
bool cad_shell_body(const CadModel *model, CadEntityId body, const CadEntityId *open_faces, size_t open_count,
                    double thickness, const CadModifyOptions *options, CadModel *out, CadEntityId *out_body,
                    Str *error);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The input is read through a ModelCView. The C builds into a fresh Model
// (Model::EditInC on an empty one, so a p-curve failure still hands back
// what was built), which replaces `out` only when the C emptied its own
// output -- the C sets out_body then, which is how the shim can tell.
#include <climits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

namespace cad {

struct ModifyOptions {
    Tolerance tolerance;
};

// One face's replacement surface. The surface's parameter domain is
// ignored and recomputed from where the face's corners end up, so a
// caller building one of these need only get its position right.
struct FaceSurface {
    EntityId face = kNoEntity;
    std::shared_ptr<const Surface> surface;
};

namespace modify_detail {
template <class F>
bool Run(Model *out, EntityId *out_body, std::string *error, F op) {
    Model fresh;
    EntityId body = INT_MIN;  // the C sets it when it empties its output
    Str e = STR_INIT;
    const bool ok = fresh.EditInC([&](CadModel *m) { return op(m, &body, &e); });
    *error = mepc::take_std(e);
    if (body != INT_MIN) {
        *out = std::move(fresh);
        *out_body = body;
    }
    return ok;
}
}  // namespace modify_detail

// Re-solves `body` against replacement surfaces, keeping its topology.
// Faces not named in `replacements` keep the surface they had.
inline bool RebuildOnSurfaces(const Model &model, EntityId body, const std::vector<FaceSurface> &replacements,
                              const ModifyOptions &options, Model *out, EntityId *out_body, std::string *error) {
    const ModelCView view(model);
    std::vector<SurfaceViewScratch> scratch(replacements.size());
    std::vector<CadSurface> views(replacements.size());
    std::vector<CadFaceSurface> c(replacements.size());
    for (std::size_t i = 0; i < replacements.size(); ++i) {
        c[i].face = replacements[i].face;
        c[i].surface = nullptr;
        if (replacements[i].surface) {
            views[i] = replacements[i].surface->View(&scratch[i]);
            c[i].surface = &views[i];
        }
    }
    const CadModifyOptions o{ToC(options.tolerance)};
    return modify_detail::Run(out, out_body, error, [&](CadModel *m, EntityId *b, Str *e) {
        return cad_rebuild_on_surfaces(view.get(), body, c.data(), c.size(), &o, m, b, e);
    });
}

// Moves every face along its own outward normal. A positive distance
// grows the body, a negative one shrinks it.
inline bool OffsetBody(const Model &model, EntityId body, double distance, const ModifyOptions &options, Model *out,
                       EntityId *out_body, std::string *error) {
    const ModelCView view(model);
    const CadModifyOptions o{ToC(options.tolerance)};
    return modify_detail::Run(out, out_body, error, [&](CadModel *m, EntityId *b, Str *e) {
        return cad_offset_body(view.get(), body, distance, &o, m, b, e);
    });
}

// Tilts each named face by `angle` about the line where it meets the
// neutral plane (see cad_draft_faces).
inline bool DraftFaces(const Model &model, EntityId body, const std::vector<EntityId> &faces,
                       const Vec3d &neutral_point, const Vec3d &pull_direction, double angle,
                       const ModifyOptions &options, Model *out, EntityId *out_body, std::string *error) {
    const ModelCView view(model);
    const CadModifyOptions o{ToC(options.tolerance)};
    return modify_detail::Run(out, out_body, error, [&](CadModel *m, EntityId *b, Str *e) {
        return cad_draft_faces(view.get(), body, faces.data(), faces.size(), ToC(neutral_point),
                               ToC(pull_direction), angle, &o, m, b, e);
    });
}

// Hollows the body out to a wall of `thickness`, opening it at each face
// in `open_faces` (see cad_shell_body).
inline bool ShellBody(const Model &model, EntityId body, const std::vector<EntityId> &open_faces, double thickness,
                      const ModifyOptions &options, Model *out, EntityId *out_body, std::string *error) {
    const ModelCView view(model);
    const CadModifyOptions o{ToC(options.tolerance)};
    return modify_detail::Run(out, out_body, error, [&](CadModel *m, EntityId *b, Str *e) {
        return cad_shell_body(view.get(), body, open_faces.data(), open_faces.size(), thickness, &o, m, b, e);
    });
}

}  // namespace cad

#endif  // __cplusplus

#endif
