// The sizing field (plans/CAD_FEM_PLAN.md Part G.1).
//
// A background octree carrying the element size to aim for at each point.
// Three things seed it, and the reason there are three is that each
// catches something the others cannot:
//
//   CURVATURE, so that a fillet gets elements across it. A face of radius
//   r turning `angle` radians per element wants a size of about r*angle
//   there, whatever the global target says -- and the global target knows
//   nothing about the fillet.
//
//   THIN WALLS, so that a plate two millimetres thick does not get one
//   element through its thickness. Curvature says nothing about this: two
//   flat faces a hair apart are both perfectly flat.
//
//   LOCAL OVERRIDES, so that a user who wants this face finer can say so.
//
// And then a gradation pass, because a field seeded from a small feature
// and left alone jumps straight back to the target one cell away, which
// puts a badly graded element right where the interesting geometry is.

#include "cad_tessellate.h"
#include "fem_mesh.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"

// std::min / std::max of two, and of an initializer list (the first
// largest or smallest wins), with their exact NaN behaviour.
static double dmin(double a, double b) { return (b < a) ? b : a; }
static double dmax(double a, double b) { return (a < b) ? b : a; }
static double dmax3(double a, double b, double c) {
    double m = a;
    if (m < b) m = b;
    if (m < c) m = c;
    return m;
}
static int imin(int a, int b) { return (b < a) ? b : a; }
static int imax(int a, int b) { return (a < b) ? b : a; }

// (int)q as HEAD's static_cast gave it on x86-64: a NaN or out-of-range
// step count (a zero or non-finite size or span) is undefined in C and
// converted to INT_MIN there, which the clamps around it then pin.
static int int_like_x86(double q) { return (q > -2147483649.0 && q < 2147483648.0) ? (int)q : INT_MIN; }

// ---------------------------------------------------------------------
// Lifecycles of the mesh types (fem_mesh.h), kept here with the first of
// its units.
// ---------------------------------------------------------------------

void fem_sizing_options_free(FemSizingOptions *o) { array_free(&o->refinements); }

void fem_sizing_options_copy(FemSizingOptions *dst, const FemSizingOptions *src) {
    if (dst == src) return;
    FemRefinements r = {NULL, 0, 0};
    array_reserve(&r, src->refinements.len + 1);
    if (src->refinements.len) memcpy(r.items, src->refinements.items, src->refinements.len * sizeof *r.items);
    r.len = src->refinements.len;
    fem_sizing_options_free(dst);
    *dst = *src;
    dst->refinements = r;
}

void fem_surface_mesh_options_free(FemSurfaceMeshOptions *o) { fem_sizing_options_free(&o->sizing); }
void fem_volume_mesh_options_free(FemVolumeMeshOptions *o) { fem_surface_mesh_options_free(&o->surface); }
void fem_sweep_mesh_options_free(FemSweepMeshOptions *o) {
    fem_sizing_options_free(&o->sizing);
    fem_surface_mesh_options_free(&o->surface);
}

void fem_surface_mesh_free(FemSurfaceMesh *m) {
    if (m->nodes.cap) array_free(&m->nodes);
    if (m->provenance.cap) array_free(&m->provenance);
    if (m->triangles.cap) array_free(&m->triangles);
    memset(m, 0, sizeof *m);
}

void fem_volume_mesh_free(FemVolumeMesh *m) {
    if (m->nodes.cap) array_free(&m->nodes);
    if (m->provenance.cap) array_free(&m->provenance);
    if (m->tets.cap) array_free(&m->tets);
    if (m->tets10.cap) array_free(&m->tets10);
    if (m->boundary.cap) array_free(&m->boundary);
    if (m->hexes.cap) array_free(&m->hexes);
    if (m->boundary_quads.cap) array_free(&m->boundary_quads);
    if (m->boundary6.cap) array_free(&m->boundary6);
    memset(m, 0, sizeof *m);
}

void fem_mesh_report_init(FemMeshReport *r) {
    memset(r, 0, sizeof *r);
    str_init(&r->error);
}

void fem_mesh_report_free(FemMeshReport *r) {
    str_free(&r->error);
    strlist_free(&r->warnings);
    fem_mesh_report_init(r);
}

// ---------------------------------------------------------------------
// The sizing field
// ---------------------------------------------------------------------

// Where a point sits in a cell's eight children.
static int child_index(const CadBox3 *box, CadVec3 p) {
    const CadVec3 centre = cad_box3_center(box);
    return (p.x >= centre.x ? 1 : 0) | (p.y >= centre.y ? 2 : 0) | (p.z >= centre.z ? 4 : 0);
}

// How far a point is from a box: zero inside it, the straight-line
// distance to its nearest face or corner outside. Using the distance to
// the *centre* instead would make even a uniform field read back as
// something other than itself, since no point but the centre is at zero.
static double distance_to_box(const CadBox3 *box, CadVec3 p) {
    const double dx = dmax3(box->x.lo - p.x, 0.0, p.x - box->x.hi);
    const double dy = dmax3(box->y.lo - p.y, 0.0, p.y - box->y.hi);
    const double dz = dmax3(box->z.lo - p.z, 0.0, p.z - box->z.hi);
    return sqrt(dx * dx + dy * dy + dz * dz);
}

static CadBox3 child_box(const CadBox3 *box, int index) {
    const CadVec3 centre = cad_box3_center(box);
    CadBox3 out;
    out.x = (index & 1) != 0 ? cad_interval(centre.x, box->x.hi) : cad_interval(box->x.lo, centre.x);
    out.y = (index & 2) != 0 ? cad_interval(centre.y, box->y.hi) : cad_interval(box->y.lo, centre.y);
    out.z = (index & 4) != 0 ? cad_interval(centre.z, box->z.hi) : cad_interval(box->z.lo, centre.z);
    return out;
}

static bool is_leaf(const FemSizingCell *c) { return c->children[0] < 0; }

void fem_sizing_field_init(FemSizingField *f) {
    f->cells = (FemSizingCells){NULL, 0, 0};
    f->extent = cad_box3_empty();
    f->target = 1.0;
    f->min_size = 0.01;
    f->max_size = 2.0;
    f->growth = 1.5;
    f->max_depth = 8;
}

void fem_sizing_field_free(FemSizingField *f) {
    array_free(&f->cells);
    fem_sizing_field_init(f);
}

void fem_sizing_field_copy(FemSizingField *dst, const FemSizingField *src) {
    if (dst == src) return;
    FemSizingCells cells = {NULL, 0, 0};
    array_reserve(&cells, src->cells.len + 1);
    if (src->cells.len) memcpy(cells.items, src->cells.items, src->cells.len * sizeof *cells.items);
    cells.len = src->cells.len;
    array_free(&dst->cells);
    *dst = *src;
    dst->cells = cells;
}

static int leaf_at(const FemSizingField *f, CadVec3 point) {
    if (f->cells.len == 0) return -1;
    int at = 0;
    for (;;) {
        const FemSizingCell *cell = &f->cells.items[at];
        if (is_leaf(cell)) return at;
        at = cell->children[child_index(&cell->box, point)];
    }
}

typedef struct Leaves {
    int *items;
    size_t len, cap;
} Leaves;

// Every leaf whose box overlaps `region`. Used to enumerate a cell's
// face neighbours exactly: a big cell may touch any number of small
// ones, and probing its face at a few points finds some of them and
// misses the rest -- which leaves the ones it missed ungraded.
static void leaves_overlapping(const FemSizingField *f, int cell, const CadBox3 *region, Leaves *out) {
    if (cell < 0 || cell >= (int)f->cells.len) return;
    const FemSizingCell *here = &f->cells.items[cell];
    if (here->box.x.hi < region->x.lo || here->box.x.lo > region->x.hi) return;
    if (here->box.y.hi < region->y.lo || here->box.y.lo > region->y.hi) return;
    if (here->box.z.hi < region->z.lo || here->box.z.lo > region->z.hi) return;
    if (is_leaf(here)) {
        array_push(out, cell);
        return;
    }
    for (int i = 0; i < 8; ++i) leaves_overlapping(f, here->children[i], region, out);
}

// Drives a size into the tree, subdividing until the leaf is no bigger
// than the size being asked for. That is the rule that makes the octree
// carry a *field* rather than a scatter of samples: a cell may only hold
// a size it is small enough to represent.
static int insert(FemSizingField *f, CadVec3 point, double size, int depth_limit) {
    if (f->cells.len == 0) return -1;
    size = dmax(size, f->min_size);
    int at = 0;
    for (int depth = 0; depth < depth_limit; ++depth) {
        const CadBox3 box = f->cells.items[at].box;
        const double width = dmax3(cad_interval_width(box.x), cad_interval_width(box.y), cad_interval_width(box.z));
        if (width <= size || depth + 1 >= depth_limit) break;
        if (is_leaf(&f->cells.items[at])) {
            // THE CHILDREN INHERIT WHAT THE CELL HAD, not what is being
            // driven in. Lowering the cell on the way down and then
            // handing that to all eight children spreads one local
            // refinement across the whole branch, which showed up as a
            // 0.1 refinement in the middle of a box making the entire box
            // 0.1. Only the leaf the point lands in takes the new size;
            // fem_sizing_field_smooth then carries the minimum back up and
            // grades it outwards, which is where a size is supposed to
            // spread.
            const CadBox3 parent = f->cells.items[at].box;
            const double inherited = f->cells.items[at].size;
            for (int i = 0; i < 8; ++i) {
                FemSizingCell child;
                child.box = child_box(&parent, i);
                child.size = inherited;
                for (int c = 0; c < 8; ++c) child.children[c] = -1;
                array_push(&f->cells, child);
                f->cells.items[at].children[i] = (int)f->cells.len - 1;
            }
        }
        at = f->cells.items[at].children[child_index(&f->cells.items[at].box, point)];
    }
    f->cells.items[at].size = dmin(f->cells.items[at].size, size);
    return at;
}

void fem_sizing_field_refine(FemSizingField *f, CadVec3 centre, double radius, double size) {
    if (f->cells.len == 0 || !(radius > 0.0)) return;
    // Driven in at a scatter of points across the ball rather than only
    // at its centre, because a single insertion refines one chain of
    // cells and leaves the rest of the ball at whatever it was.
    const int steps = 3;
    for (int i = -steps; i <= steps; ++i) {
        for (int j = -steps; j <= steps; ++j) {
            for (int k = -steps; k <= steps; ++k) {
                const CadVec3 offset = cad_v3((double)i, (double)j, (double)k);
                if (cad_v3_length(offset) > (double)steps) continue;
                insert(f, cad_v3_add(centre, cad_v3_scale(offset, radius / (double)steps)), size, f->max_depth);
            }
        }
    }
}

// A thin slab just outside one face of `box`, `nudge` deep.
static CadBox3 slab_beside(const CadBox3 *box, int axis, int side, double nudge) {
    CadBox3 slab = *box;
    CadInterval *along = axis == 0 ? &slab.x : (axis == 1 ? &slab.y : &slab.z);
    if (side < 0) {
        along->hi = along->lo - nudge * 0.5;
        along->lo = along->hi - nudge * 0.5;
    } else {
        along->lo = along->hi + nudge * 0.5;
        along->hi = along->lo + nudge * 0.5;
    }
    return slab;
}

// The gradation pass.
//
// THE RULE IS PER UNIT OF DISTANCE, NOT PER CELL. "Neighbouring cells may
// differ by at most `growth`" sounds right and is not: how fast the size
// then grows depends on how finely the octree happens to be divided
// there, so a seed far from anything else grows four times across a
// coarse region and forty times across a fine one. The condition a
// mesher actually wants is Lipschitz -- the size may increase by at most
// (growth - 1) per unit travelled -- which is a statement about the
// model and not about the data structure. Relaxed outwards from the
// small cells until nothing changes.
void fem_sizing_field_smooth(FemSizingField *f) {
    if (f->cells.len == 0) return;
    if (!(f->growth > 1.0)) return;
    // Leaves only: an interior cell's size is the minimum of its
    // children's and is recomputed at the end.
    Leaves leaves = {NULL, 0, 0};
    for (size_t i = 0; i < f->cells.len; ++i) {
        if (is_leaf(&f->cells.items[i])) array_push(&leaves, (int)i);
    }
    // Relaxation by repeated sweeps. The number of sweeps needed is the
    // number of cells a small size has to travel, which is bounded by the
    // tree's width; twenty is comfortably more than eight levels needs.
    Leaves neighbours = {NULL, 0, 0};
    for (int pass = 0; pass < 40; ++pass) {
        bool changed = false;
        for (size_t i = 0; i < leaves.len; ++i) {
            FemSizingCell *cell = &f->cells.items[leaves.items[i]];
            const CadBox3 box = cell->box;
            const double nudge = f->min_size * 0.25;
            array_clear(&neighbours);
            for (int axis = 0; axis < 3; ++axis) {
                for (int side = -1; side <= 1; side += 2) {
                    // A thin slab just outside one face, and every leaf
                    // that overlaps it. Exact, where probing the face at
                    // a few points is not: a coarse cell next to a dozen
                    // fine ones has a dozen neighbours, and the ones a
                    // probe misses are the ones that never get graded.
                    const CadBox3 slab = slab_beside(&box, axis, side, nudge);
                    leaves_overlapping(f, 0, &slab, &neighbours);
                }
            }
            const CadVec3 centre = cad_box3_center(&box);
            for (size_t n = 0; n < neighbours.len; ++n) {
                const FemSizingCell *other = &f->cells.items[neighbours.items[n]];
                const double distance = dmax(nudge, distance_to_box(&other->box, centre));
                const double allowed = other->size + (f->growth - 1.0) * distance;
                if (cell->size > allowed) {
                    cell->size = allowed;
                    changed = true;
                }
            }
        }
        if (!changed) break;
    }
    array_free(&leaves);
    array_free(&neighbours);
    // Interior cells carry the smallest of their children, so a coarse
    // lookup never over-estimates.
    for (size_t i = f->cells.len; i-- > 0;) {
        if (is_leaf(&f->cells.items[i])) continue;
        double smallest = f->cells.items[i].size;
        for (int c = 0; c < 8; ++c) smallest = dmin(smallest, f->cells.items[f->cells.items[i].children[c]].size);
        f->cells.items[i].size = smallest;
    }
}

double fem_sizing_field_at(const FemSizingField *f, CadVec3 point) {
    if (f->cells.len == 0) return f->target;
    // Outside the tree, the nearest cell's size. The volume mesher asks
    // about circumcentres that wander out, and answering "no idea" would
    // make it refuse points it should merely have sized coarsely.
    CadVec3 clamped = point;
    clamped.x = dmax(f->extent.x.lo, dmin(f->extent.x.hi, clamped.x));
    clamped.y = dmax(f->extent.y.lo, dmin(f->extent.y.hi, clamped.y));
    clamped.z = dmax(f->extent.z.lo, dmin(f->extent.z.hi, clamped.z));
    const int leaf = leaf_at(f, clamped);
    if (leaf < 0) return f->target;

    // THE LIPSCHITZ ENVELOPE OF THE NEIGHBOURHOOD, not the cell's own
    // constant. An octree stores one size per cell, so reading it back
    // raw gives a field that jumps at cell boundaries -- which are
    // invisible, have nothing to do with the geometry, and would put a
    // step change in element size wherever one happened to fall. Taking
    // the smallest of (a nearby cell's size plus the gradient times the
    // distance to it) gives back exactly the continuous field the
    // gradation pass promised.
    const CadBox3 box = f->cells.items[leaf].box;
    const double gradient = f->growth - 1.0;
    double best = f->cells.items[leaf].size + gradient * distance_to_box(&box, clamped);
    const double nudge = f->min_size * 0.25;
    Leaves neighbours = {NULL, 0, 0};
    for (int axis = 0; axis < 3; ++axis) {
        for (int side = -1; side <= 1; side += 2) {
            const CadBox3 slab = slab_beside(&box, axis, side, nudge);
            leaves_overlapping(f, 0, &slab, &neighbours);
        }
    }
    for (size_t n = 0; n < neighbours.len; ++n) {
        const FemSizingCell *other = &f->cells.items[neighbours.items[n]];
        best = dmin(best, other->size + gradient * distance_to_box(&other->box, clamped));
    }
    array_free(&neighbours);
    return dmax(f->min_size, dmin(f->max_size, best));
}

// The curvature sizing of one face (see fem_sizing_field_build).
typedef struct CurvatureCtx {
    const CadSurface *surface;
    const FemSizingField *field;
    double curvature_angle;
} CurvatureCtx;

static double size_at(const CurvatureCtx *c, double u, double v) {
    double k1 = 0.0;
    double k2 = 0.0;
    cad_surface_principal_curvatures(c->surface, u, v, &k1, &k2);
    const double curvature = dmax(fabs(k1), fabs(k2));
    if (!(curvature > 0.0) || !isfinite(curvature)) return c->field->target;
    return dmax(c->field->min_size, dmin(c->field->target, c->curvature_angle / curvature));
}

// How long the domain is in space along one direction, so the sample
// count can be chosen in units the size is measured in.
//
// WALKED, NOT MEASURED END TO END. A closed surface's two ends are the
// same point, so subtracting them gives zero and the sampling collapses
// to three positions around a cylinder -- which then seeds the field at
// three angles and leaves the rest of the circumference at the target.
static double walk(const CadSurface *surface, double u_lo, double u_hi, double v_lo, double v_hi, bool along_u) {
    double total = 0.0;
    const int steps = 8;
    CadVec3 previous = {0.0, 0.0, 0.0};
    for (int k = 0; k <= steps; ++k) {
        const double s = (double)k / (double)steps;
        const CadVec3 here = along_u ? cad_surface_point(surface, u_lo + (u_hi - u_lo) * s, 0.5 * (v_lo + v_hi))
                                     : cad_surface_point(surface, 0.5 * (u_lo + u_hi), v_lo + (v_hi - v_lo) * s);
        if (k > 0) total += cad_v3_length(cad_v3_sub(here, previous));
        previous = here;
    }
    return total;
}

bool fem_sizing_field_build(FemSizingField *f, const CadModel *model, const CadEntityId *bodies, size_t body_count,
                            const FemSizingOptions *options, Str *error) {
    str_clear(error);
    array_clear(&f->cells);
    if (body_count == 0) {
        str_set(error, sv_from_cstr("there are no bodies to size"));
        return false;
    }

    CadBox3 extent = cad_box3_empty();
    CadEntityIds vertices = {NULL, 0, 0};
    for (size_t b = 0; b < body_count; ++b) {
        const CadBody *solid = cad_model_body(model, bodies[b]);
        if (solid == NULL) continue;
        for (size_t s = 0; s < solid->shells.len; ++s) {
            const CadEntityId shell = solid->shells.items[s];
            cad_model_vertices_of_shell(model, shell, &vertices);
            for (size_t v = 0; v < vertices.len; ++v) {
                cad_box3_expand(&extent, cad_model_vertex(model, vertices.items[v])->point);
            }
            const CadShell *shell_entity = cad_model_shell(model, shell);
            for (size_t i = 0; i < shell_entity->faces.len; ++i) {
                const CadBox3 face_box = cad_model_bounds_of_face(model, shell_entity->faces.items[i]);
                if (cad_box3_is_empty(&face_box)) continue;
                cad_box3_expand(&extent, cad_v3(face_box.x.lo, face_box.y.lo, face_box.z.lo));
                cad_box3_expand(&extent, cad_v3(face_box.x.hi, face_box.y.hi, face_box.z.hi));
            }
        }
    }
    array_free(&vertices);
    if (cad_box3_is_empty(&extent)) {
        str_set(error, sv_from_cstr("the bodies have no extent"));
        return false;
    }
    const double diagonal =
        cad_v3_length(cad_v3(cad_interval_width(extent.x), cad_interval_width(extent.y), cad_interval_width(extent.z)));
    f->target = options->target > 0.0 ? options->target : diagonal / 20.0;
    f->min_size = options->min_size > 0.0 ? options->min_size : f->target / 100.0;
    f->max_size = options->max_size > 0.0 ? options->max_size : f->target * 2.0;
    f->growth = dmax(1.01, options->growth);
    f->max_depth = imax(1, options->max_depth);

    // The root is a cube: an octree over a long thin box would otherwise
    // have cells as long as the box however deep it went.
    const CadVec3 centre = cad_box3_center(&extent);
    const double half = dmax(diagonal, 1e-9) * 0.55;
    f->extent = cad_box3_empty();
    cad_box3_expand(&f->extent, cad_v3_sub(centre, cad_v3(half, half, half)));
    cad_box3_expand(&f->extent, cad_v3_add(centre, cad_v3(half, half, half)));
    FemSizingCell root;
    root.box = f->extent;
    root.size = f->target;
    for (int c = 0; c < 8; ++c) root.children[c] = -1;
    array_push(&f->cells, root);

    // --- Curvature ---------------------------------------------------------
    //
    // Sampled over each face's parameter domain rather than at its
    // corners: a fillet's curvature is the same everywhere on it, but a
    // blended or NURBS face's is not, and the corners are exactly where a
    // face is least curved.
    // SAMPLED TWICE, and the second time at a density set by what the
    // first found. A fixed grid cannot work: seven samples along a
    // cylinder twenty units long are three units apart, while the size
    // they are asking for is a third of a unit, so the field ends up with
    // forty-nine fine cells and coarse everything between them. The first
    // pass finds the smallest size the face wants; the second lays it
    // down closely enough to cover.
    for (size_t b = 0; b < body_count; ++b) {
        const CadBody *solid = cad_model_body(model, bodies[b]);
        if (solid == NULL) continue;
        for (size_t s = 0; s < solid->shells.len; ++s) {
            const CadShell *shell = cad_model_shell(model, solid->shells.items[s]);
            for (size_t fi = 0; fi < shell->faces.len; ++fi) {
                const CadFace *face = cad_model_face(model, shell->faces.items[fi]);
                const CadSurface *surface = cad_model_surface_at(model, face->surface);
                if (surface == NULL) continue;
                double u_lo = 0.0;
                double u_hi = 0.0;
                double v_lo = 0.0;
                double v_hi = 0.0;
                cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
                const CurvatureCtx ctx = {surface, f, options->curvature_angle};
                double smallest = f->target;
                for (int i = 0; i <= 6; ++i) {
                    for (int j = 0; j <= 6; ++j) {
                        smallest = dmin(smallest, size_at(&ctx, u_lo + (u_hi - u_lo) * (double)i / 6.0,
                                                          v_lo + (v_hi - v_lo) * (double)j / 6.0));
                    }
                }
                // A flat face asks for nothing, so there is nothing to
                // lay down and no reason to walk it.
                if (!(smallest < f->target * 0.999)) continue;
                const double span_u = walk(surface, u_lo, u_hi, v_lo, v_hi, true);
                const double span_v = walk(surface, u_lo, u_hi, v_lo, v_hi, false);
                const int cap = 96;
                const int steps_u = imax(2, imin(cap, int_like_x86(ceil(span_u / (smallest * 0.7)))));
                const int steps_v = imax(2, imin(cap, int_like_x86(ceil(span_v / (smallest * 0.7)))));
                for (int i = 0; i <= steps_u; ++i) {
                    for (int j = 0; j <= steps_v; ++j) {
                        const double u = u_lo + (u_hi - u_lo) * (double)i / (double)steps_u;
                        const double v = v_lo + (v_hi - v_lo) * (double)j / (double)steps_v;
                        insert(f, cad_surface_point(surface, u, v), size_at(&ctx, u, v), f->max_depth);
                    }
                }
            }
        }
    }

    // --- Thin walls ---------------------------------------------------------
    //
    // Found on the tessellation rather than on the B-rep: the question is
    // "how far is it through the material from here", which is a ray cast
    // and wants triangles. A face's own triangles are excluded from its
    // own cast, or every face would find itself at zero distance.
    if (options->thin_wall) {
        CadTessellationMesh mesh;
        memset(&mesh, 0, sizeof mesh);
        Str tessellation_error = STR_INIT;
        const CadTessellationOptions tessellation_options = CAD_TESSELLATION_OPTIONS_INIT;
        bool built = true;
        for (size_t b = 0; b < body_count; ++b) {
            CadTessellationMesh one;
            memset(&one, 0, sizeof one);
            if (!cad_tessellate_body(model, bodies[b], &tessellation_options, &one, &tessellation_error)) {
                cad_tessellation_mesh_free(&one);
                built = false;
                break;
            }
            const int base = cad_tessellation_mesh_vertex_count(&mesh);
            for (size_t i = 0; i < one.positions.len; ++i) array_push(&mesh.positions, one.positions.items[i]);
            for (size_t i = 0; i < one.normals.len; ++i) array_push(&mesh.normals, one.normals.items[i]);
            for (size_t i = 0; i < one.indices.len; ++i) array_push(&mesh.indices, base + one.indices.items[i]);
            for (size_t i = 0; i < one.triangle_face.len; ++i)
                array_push(&mesh.triangle_face, one.triangle_face.items[i]);
            cad_tessellation_mesh_free(&one);
        }
        str_free(&tessellation_error);
        if (built) {
            const size_t triangles = (size_t)cad_tessellation_mesh_triangle_count(&mesh);
            const CadVec3 *positions = mesh.positions.items;
            const int *indices = mesh.indices.items;
            // SAMPLED ACROSS EACH TRIANGLE, not only at its centroid. A
            // plate forty units square is two triangles per face, so a
            // seed at the centroid alone refines one chain of cells and
            // leaves the middle of the plate at the target -- which is
            // exactly the shape this pass exists to catch. The sampling
            // density is set by the size being looked for rather than by
            // a constant: a triangle much bigger than the target needs
            // many samples and one about the target's size needs one.
            const int budget = triangles > 4000 ? 1 : (triangles > 500 ? 3 : 12);
            for (size_t t = 0; t < triangles; ++t) {
                const CadVec3 a = positions[indices[t * 3]];
                const CadVec3 b = positions[indices[t * 3 + 1]];
                const CadVec3 c = positions[indices[t * 3 + 2]];
                const CadVec3 normal = cad_v3_cross(cad_v3_sub(b, a), cad_v3_sub(c, a));
                if (!(cad_v3_length_squared(normal) > 0.0)) continue;
                const CadVec3 inward = cad_v3_scale(cad_v3_normalized(normal), -1.0);
                const double longest = dmax3(cad_v3_length(cad_v3_sub(b, a)), cad_v3_length(cad_v3_sub(c, b)),
                                             cad_v3_length(cad_v3_sub(a, c)));
                const int steps = imax(1, imin(budget, int_like_x86(ceil(longest / (f->target * 0.5)))));
                for (int i = 0; i <= steps; ++i) {
                    for (int j = 0; i + j <= steps; ++j) {
                        const double wa = (double)(steps - i - j) / steps;
                        const double wb = (double)i / steps;
                        const double wc = (double)j / steps;
                        const CadVec3 from =
                            cad_v3_add(cad_v3_add(cad_v3_scale(a, wa), cad_v3_scale(b, wb)), cad_v3_scale(c, wc));
                        double nearest = HUGE_VAL;
                        for (size_t other = 0; other < triangles; ++other) {
                            if (other == t) continue;
                            const CadVec3 p0 = positions[indices[other * 3]];
                            const CadVec3 p1 = positions[indices[other * 3 + 1]];
                            const CadVec3 p2 = positions[indices[other * 3 + 2]];
                            const CadVec3 edge1 = cad_v3_sub(p1, p0);
                            const CadVec3 edge2 = cad_v3_sub(p2, p0);
                            const CadVec3 h = cad_v3_cross(inward, edge2);
                            const double determinant = cad_v3_dot(edge1, h);
                            if (fabs(determinant) < 1e-15) continue;
                            const double inverse = 1.0 / determinant;
                            const CadVec3 s = cad_v3_sub(from, p0);
                            const double u = inverse * cad_v3_dot(s, h);
                            if (u < 0.0 || u > 1.0) continue;
                            const CadVec3 q = cad_v3_cross(s, edge1);
                            const double v = inverse * cad_v3_dot(inward, q);
                            if (v < 0.0 || u + v > 1.0) continue;
                            const double distance = inverse * cad_v3_dot(edge2, q);
                            if (!(distance > f->target * 1e-6) || distance >= nearest) continue;
                            // THE FAR SIDE OF A WALL FACES BACK AT YOU.
                            // Without that, a sample sitting on a reflex
                            // edge shoots along the plane of the face
                            // that meets it there, and a ray coplanar
                            // with a triangle reports a hit at very
                            // nearly zero distance -- a wall of no
                            // thickness, which drives the size to its
                            // floor and buries the body in elements. On
                            // an L-shaped block three samples out of
                            // thousands did that and took the surface
                            // mesh from about two hundred triangles to
                            // four and a half thousand. A grazed face is
                            // edge-on to the ray, so its normal is
                            // perpendicular to it and this rejects it,
                            // while the real far side of a wall points
                            // back along the ray and passes easily.
                            const CadVec3 hit_normal = cad_v3_cross(edge1, edge2);
                            const double facing = cad_v3_length_squared(hit_normal) > 0.0
                                                      ? cad_v3_dot(cad_v3_normalized(hit_normal), inward)
                                                      : 0.0;
                            if (facing < 0.1) continue;
                            nearest = distance;
                        }
                        if (!isfinite(nearest)) continue;
                        if (nearest >= f->target * (double)options->thin_wall_elements) {
                            // Not thin: the target already puts enough
                            // elements through it.
                            continue;
                        }
                        const double size = dmax(f->min_size, nearest / imax(1, options->thin_wall_elements));
                        // Both faces of the wall and the material between
                        // them, so the interior is sized too rather than
                        // only its skin.
                        insert(f, from, size, f->max_depth);
                        insert(f, cad_v3_add(from, cad_v3_scale(inward, nearest * 0.5)), size, f->max_depth);
                    }
                }
            }
        }
        cad_tessellation_mesh_free(&mesh);
    }

    // The caller's own refinements, before the smoothing, so that the
    // growth limit grades away from them as it does from every other
    // source of size. Applied after them and not before, because a
    // refinement asked for explicitly should win over the geometry's own
    // opinion rather than be averaged with it.
    for (size_t i = 0; i < options->refinements.len; ++i) {
        const FemRefinement *refinement = &options->refinements.items[i];
        if (!(refinement->radius > 0.0) || !(refinement->size > 0.0)) continue;
        fem_sizing_field_refine(f, refinement->centre, refinement->radius, refinement->size);
    }

    fem_sizing_field_smooth(f);
    return true;
}
