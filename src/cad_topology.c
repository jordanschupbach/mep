#include "cad_topology.h"

#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"

static CadEntityIds ids_copy(const CadEntityId *ids, size_t count) {
    CadEntityIds out = CAD_ENTITY_IDS_INIT;
    if (count > 0) {
        array_reserve(&out, count);
        memcpy(out.items, ids, count * sizeof *ids);
        out.len = count;
    }
    return out;
}

static bool ids_contains(const CadEntityIds *ids, CadEntityId id) {
    for (size_t i = 0; i < ids->len; ++i)
        if (ids->items[i] == id) return true;
    return false;
}

void cad_loop_init(CadLoop *l) {
    memset(l, 0, sizeof *l);
    l->id = CAD_NO_ENTITY;
    l->face = CAD_NO_ENTITY;
    l->is_outer = true;
}
void cad_loop_copy(CadLoop *dst, const CadLoop *src) {
    *dst = *src;
    dst->coedges = ids_copy(src->coedges.items, src->coedges.len);
}
void cad_loop_free(CadLoop *l) {
    array_free(&l->coedges);
    cad_loop_init(l);
}

void cad_face_init(CadFace *f) {
    memset(f, 0, sizeof *f);
    f->id = CAD_NO_ENTITY;
    f->surface = -1;
    f->orientation = CAD_FORWARD;
    f->shell = CAD_NO_ENTITY;
    f->tolerance = 1e-7;
}
void cad_face_copy(CadFace *dst, const CadFace *src) {
    *dst = *src;
    dst->loops = ids_copy(src->loops.items, src->loops.len);
    dst->name = str_from(str_view(&src->name));
}
void cad_face_free(CadFace *f) {
    array_free(&f->loops);
    str_free(&f->name);
    cad_face_init(f);
}

void cad_shell_init(CadShell *s) {
    memset(s, 0, sizeof *s);
    s->id = CAD_NO_ENTITY;
    s->is_outer = true;
    s->body = CAD_NO_ENTITY;
}
void cad_shell_copy(CadShell *dst, const CadShell *src) {
    *dst = *src;
    dst->faces = ids_copy(src->faces.items, src->faces.len);
}
void cad_shell_free(CadShell *s) {
    array_free(&s->faces);
    cad_shell_init(s);
}

void cad_body_init(CadBody *b) {
    memset(b, 0, sizeof *b);
    b->id = CAD_NO_ENTITY;
}
void cad_body_copy(CadBody *dst, const CadBody *src) {
    *dst = *src;
    dst->shells = ids_copy(src->shells.items, src->shells.len);
    dst->name = str_from(str_view(&src->name));
}
void cad_body_free(CadBody *b) {
    array_free(&b->shells);
    str_free(&b->name);
    cad_body_init(b);
}

void cad_model_init(CadModel *m) { memset(m, 0, sizeof *m); }

static void free_curve(CadCurve3 *c) {
    if (c == NULL) return;
    cad_curve3_free(c);
    free(c);
}

static void free_surface(CadSurface *s) {
    if (s == NULL) return;
    cad_surface_free(s);
    free(s);
}

static void free_curves(CadCurvePtrs *t) {
    if (t->cap == 0) return;
    for (size_t i = 0; i < t->len; ++i) free_curve(t->items[i]);
    array_free(t);
}

void cad_model_free(CadModel *m) {
    if (m->cxx_cache != NULL && m->cxx_cache_free != NULL) m->cxx_cache_free(m->cxx_cache);
    if (m->loops.cap > 0) {
        for (size_t i = 0; i < m->loops.len; ++i) cad_loop_free(&m->loops.items[i]);
    }
    if (m->faces.cap > 0) {
        for (size_t i = 0; i < m->faces.len; ++i) cad_face_free(&m->faces.items[i]);
    }
    if (m->shells.cap > 0) {
        for (size_t i = 0; i < m->shells.len; ++i) cad_shell_free(&m->shells.items[i]);
    }
    if (m->bodies.cap > 0) {
        for (size_t i = 0; i < m->bodies.len; ++i) cad_body_free(&m->bodies.items[i]);
    }
    if (m->vertices.cap > 0) array_free(&m->vertices);
    if (m->edges.cap > 0) array_free(&m->edges);
    if (m->coedges.cap > 0) array_free(&m->coedges);
    if (m->loops.cap > 0) array_free(&m->loops);
    if (m->faces.cap > 0) array_free(&m->faces);
    if (m->shells.cap > 0) array_free(&m->shells);
    if (m->bodies.cap > 0) array_free(&m->bodies);
    free_curves(&m->curves);
    free_curves(&m->pcurves);
    if (m->surfaces.cap > 0) {
        for (size_t i = 0; i < m->surfaces.len; ++i) free_surface(m->surfaces.items[i]);
        array_free(&m->surfaces);
    }
    cad_model_init(m);
}

void cad_model_copy(CadModel *dst, const CadModel *src) {
    cad_model_init(dst);
    for (size_t i = 0; i < src->vertices.len; ++i) array_push(&dst->vertices, src->vertices.items[i]);
    for (size_t i = 0; i < src->edges.len; ++i) array_push(&dst->edges, src->edges.items[i]);
    for (size_t i = 0; i < src->coedges.len; ++i) array_push(&dst->coedges, src->coedges.items[i]);
    for (size_t i = 0; i < src->loops.len; ++i) {
        CadLoop l;
        cad_loop_copy(&l, &src->loops.items[i]);
        array_push(&dst->loops, l);
    }
    for (size_t i = 0; i < src->faces.len; ++i) {
        CadFace f;
        cad_face_copy(&f, &src->faces.items[i]);
        array_push(&dst->faces, f);
    }
    for (size_t i = 0; i < src->shells.len; ++i) {
        CadShell s;
        cad_shell_copy(&s, &src->shells.items[i]);
        array_push(&dst->shells, s);
    }
    for (size_t i = 0; i < src->bodies.len; ++i) {
        CadBody b;
        cad_body_copy(&b, &src->bodies.items[i]);
        array_push(&dst->bodies, b);
    }
    const CadCurvePtrs *tables[2] = {&src->curves, &src->pcurves};
    CadCurvePtrs *into[2] = {&dst->curves, &dst->pcurves};
    for (int t = 0; t < 2; ++t) {
        for (size_t i = 0; i < tables[t]->len; ++i) {
            const CadCurve3 *c = tables[t]->items[i];
            CadCurve3 *copy = NULL;
            if (c != NULL) {
                copy = xcalloc(1, sizeof *copy);  // (the copy assigns: it frees what dst held)
                cad_curve3_copy(copy, c);
            }
            array_push(into[t], copy);
        }
    }
    for (size_t i = 0; i < src->surfaces.len; ++i) {
        const CadSurface *s = src->surfaces.items[i];
        CadSurface *copy = NULL;
        if (s != NULL) {
            copy = xcalloc(1, sizeof *copy);
            cad_surface_copy(copy, s);
        }
        array_push(&dst->surfaces, copy);
    }
}

// ---------------------------------------------------------------------
// Geometry
// ---------------------------------------------------------------------

static int push_curve(CadCurvePtrs *t, CadCurve3 curve) {
    CadCurve3 *heap = xmalloc(sizeof *heap);
    *heap = curve;
    array_push(t, heap);
    return (int)t->len - 1;
}

int cad_model_add_curve(CadModel *m, CadCurve3 curve) { return push_curve(&m->curves, curve); }

int cad_model_add_surface(CadModel *m, CadSurface surface) {
    CadSurface *heap = xmalloc(sizeof *heap);
    *heap = surface;
    array_push(&m->surfaces, heap);
    return (int)m->surfaces.len - 1;
}

int cad_model_add_pcurve(CadModel *m, CadCurve3 pcurve) { return push_curve(&m->pcurves, pcurve); }

const CadCurve3 *cad_model_curve_at(const CadModel *m, int index) {
    if (index < 0 || (size_t)index >= m->curves.len) return NULL;
    return m->curves.items[index];
}

const CadSurface *cad_model_surface_at(const CadModel *m, int index) {
    if (index < 0 || (size_t)index >= m->surfaces.len) return NULL;
    return m->surfaces.items[index];
}

const CadCurve3 *cad_model_pcurve_at(const CadModel *m, int index) {
    if (index < 0 || (size_t)index >= m->pcurves.len) return NULL;
    return m->pcurves.items[index];
}

// ---------------------------------------------------------------------
// Access
// ---------------------------------------------------------------------

#define LOOKUP(table, id) (((id) < 0 || (size_t)(id) >= (table).len) ? NULL : &(table).items[(id)])

const CadVertex *cad_model_vertex(const CadModel *m, CadEntityId id) { return LOOKUP(m->vertices, id); }
const CadEdge *cad_model_edge(const CadModel *m, CadEntityId id) { return LOOKUP(m->edges, id); }
const CadCoEdge *cad_model_coedge(const CadModel *m, CadEntityId id) { return LOOKUP(m->coedges, id); }
const CadLoop *cad_model_loop(const CadModel *m, CadEntityId id) { return LOOKUP(m->loops, id); }
const CadFace *cad_model_face(const CadModel *m, CadEntityId id) { return LOOKUP(m->faces, id); }
const CadShell *cad_model_shell(const CadModel *m, CadEntityId id) { return LOOKUP(m->shells, id); }
const CadBody *cad_model_body(const CadModel *m, CadEntityId id) { return LOOKUP(m->bodies, id); }
CadVertex *cad_model_vertex_mut(CadModel *m, CadEntityId id) { return LOOKUP(m->vertices, id); }
CadEdge *cad_model_edge_mut(CadModel *m, CadEntityId id) { return LOOKUP(m->edges, id); }
CadCoEdge *cad_model_coedge_mut(CadModel *m, CadEntityId id) { return LOOKUP(m->coedges, id); }
CadLoop *cad_model_loop_mut(CadModel *m, CadEntityId id) { return LOOKUP(m->loops, id); }
CadFace *cad_model_face_mut(CadModel *m, CadEntityId id) { return LOOKUP(m->faces, id); }
CadShell *cad_model_shell_mut(CadModel *m, CadEntityId id) { return LOOKUP(m->shells, id); }
CadBody *cad_model_body_mut(CadModel *m, CadEntityId id) { return LOOKUP(m->bodies, id); }

// ---------------------------------------------------------------------
// Topology creation
// ---------------------------------------------------------------------

CadEntityId cad_model_add_vertex(CadModel *m, CadVec3 point, double tolerance) {
    CadVertex v;
    v.id = (CadEntityId)m->vertices.len;
    v.point = point;
    v.tolerance = tolerance;
    array_push(&m->vertices, v);
    return v.id;
}

CadEntityId cad_model_add_edge(CadModel *m, int curve, CadEntityId start_vertex, CadEntityId end_vertex,
                               double t_start, double t_end, double tolerance) {
    CadEdge e;
    e.id = (CadEntityId)m->edges.len;
    e.curve = curve;
    e.start_vertex = start_vertex;
    e.end_vertex = end_vertex;
    e.t_start = t_start;
    e.t_end = t_end;
    e.tolerance = tolerance;
    array_push(&m->edges, e);
    return e.id;
}

CadEntityId cad_model_add_coedge(CadModel *m, CadEntityId edge, CadOrientation orientation, int pcurve) {
    CadCoEdge c;
    c.id = (CadEntityId)m->coedges.len;
    c.edge = edge;
    c.orientation = orientation;
    c.pcurve = pcurve;
    c.loop = CAD_NO_ENTITY;
    array_push(&m->coedges, c);
    return c.id;
}

CadEntityId cad_model_add_loop(CadModel *m, const CadEntityId *coedges, size_t count, bool is_outer) {
    CadLoop l;
    cad_loop_init(&l);
    l.id = (CadEntityId)m->loops.len;
    l.coedges = ids_copy(coedges, count);
    l.is_outer = is_outer;
    array_push(&m->loops, l);
    // Back-link, so a coedge can find its loop without a search.
    for (size_t i = 0; i < count; ++i) {
        CadCoEdge *coedge = cad_model_coedge_mut(m, coedges[i]);
        if (coedge != NULL) coedge->loop = l.id;
    }
    return l.id;
}

CadEntityId cad_model_add_face(CadModel *m, int surface, CadOrientation orientation, const CadEntityId *loops,
                               size_t count, const char *name, double tolerance) {
    CadFace f;
    cad_face_init(&f);
    f.id = (CadEntityId)m->faces.len;
    f.surface = surface;
    f.orientation = orientation;
    f.loops = ids_copy(loops, count);
    f.tolerance = tolerance;
    if (name != NULL) f.name = str_from_cstr(name);
    array_push(&m->faces, f);
    for (size_t i = 0; i < count; ++i) {
        CadLoop *loop = cad_model_loop_mut(m, loops[i]);
        if (loop != NULL) loop->face = f.id;
    }
    return f.id;
}

CadEntityId cad_model_add_shell(CadModel *m, const CadEntityId *faces, size_t count, bool is_outer) {
    CadShell s;
    cad_shell_init(&s);
    s.id = (CadEntityId)m->shells.len;
    s.faces = ids_copy(faces, count);
    s.is_outer = is_outer;
    array_push(&m->shells, s);
    for (size_t i = 0; i < count; ++i) {
        CadFace *face = cad_model_face_mut(m, faces[i]);
        if (face != NULL) face->shell = s.id;
    }
    return s.id;
}

CadEntityId cad_model_add_body(CadModel *m, const CadEntityId *shells, size_t count, const char *name) {
    CadBody b;
    cad_body_init(&b);
    b.id = (CadEntityId)m->bodies.len;
    b.shells = ids_copy(shells, count);
    if (name != NULL) b.name = str_from_cstr(name);
    array_push(&m->bodies, b);
    for (size_t i = 0; i < count; ++i) {
        CadShell *shell = cad_model_shell_mut(m, shells[i]);
        if (shell != NULL) shell->body = b.id;
    }
    return b.id;
}

// ---------------------------------------------------------------------
// Derived queries
// ---------------------------------------------------------------------

void cad_model_coedges_of_edge(const CadModel *m, CadEntityId edge, CadEntityIds *out) {
    array_clear(out);
    for (size_t i = 0; i < m->coedges.len; ++i) {
        if (m->coedges.items[i].edge == edge) array_push(out, m->coedges.items[i].id);
    }
}

void cad_model_faces_of_edge(const CadModel *m, CadEntityId edge, CadEntityIds *out) {
    CadEntityIds coedges = CAD_ENTITY_IDS_INIT;
    cad_model_coedges_of_edge(m, edge, &coedges);
    array_clear(out);
    for (size_t i = 0; i < coedges.len; ++i) {
        const CadCoEdge *coedge = cad_model_coedge(m, coedges.items[i]);
        if (coedge == NULL) continue;
        const CadLoop *loop = cad_model_loop(m, coedge->loop);
        if (loop == NULL || loop->face == CAD_NO_ENTITY) continue;
        if (!ids_contains(out, loop->face)) array_push(out, loop->face);
    }
    array_free(&coedges);
}

// Appends the face's edges not already in `out`.
static void add_edges_of_face(const CadModel *m, CadEntityId face, CadEntityIds *out) {
    const CadFace *f = cad_model_face(m, face);
    if (f == NULL) return;
    for (size_t i = 0; i < f->loops.len; ++i) {
        const CadLoop *loop = cad_model_loop(m, f->loops.items[i]);
        if (loop == NULL) continue;
        for (size_t j = 0; j < loop->coedges.len; ++j) {
            const CadCoEdge *coedge = cad_model_coedge(m, loop->coedges.items[j]);
            if (coedge == NULL) continue;
            if (!ids_contains(out, coedge->edge)) array_push(out, coedge->edge);
        }
    }
}

void cad_model_edges_of_face(const CadModel *m, CadEntityId face, CadEntityIds *out) {
    array_clear(out);
    add_edges_of_face(m, face, out);
}

void cad_model_edges_of_shell(const CadModel *m, CadEntityId shell, CadEntityIds *out) {
    array_clear(out);
    const CadShell *s = cad_model_shell(m, shell);
    if (s == NULL) return;
    // Each face's edges deduplicated, then merged in order: the same
    // sequence as collecting them face by face.
    CadEntityIds face_edges = CAD_ENTITY_IDS_INIT;
    for (size_t i = 0; i < s->faces.len; ++i) {
        cad_model_edges_of_face(m, s->faces.items[i], &face_edges);
        for (size_t j = 0; j < face_edges.len; ++j) {
            if (!ids_contains(out, face_edges.items[j])) array_push(out, face_edges.items[j]);
        }
    }
    array_free(&face_edges);
}

void cad_model_vertices_of_shell(const CadModel *m, CadEntityId shell, CadEntityIds *out) {
    CadEntityIds edges = CAD_ENTITY_IDS_INIT;
    cad_model_edges_of_shell(m, shell, &edges);
    array_clear(out);
    for (size_t i = 0; i < edges.len; ++i) {
        const CadEdge *edge = cad_model_edge(m, edges.items[i]);
        if (edge == NULL) continue;
        const CadEntityId ends[2] = {edge->start_vertex, edge->end_vertex};
        for (int k = 0; k < 2; ++k) {
            if (ends[k] != CAD_NO_ENTITY && !ids_contains(out, ends[k])) array_push(out, ends[k]);
        }
    }
    array_free(&edges);
}

CadTopologyCounts cad_model_counts_of_shell(const CadModel *m, CadEntityId shell) {
    CadTopologyCounts counts = {0, 0, 0, 0, 0, 0};
    const CadShell *s = cad_model_shell(m, shell);
    if (s == NULL) return counts;
    counts.shells = 1;
    counts.faces = (int)s->faces.len;
    CadEntityIds list = CAD_ENTITY_IDS_INIT;
    cad_model_edges_of_shell(m, shell, &list);
    counts.edges = (int)list.len;
    cad_model_vertices_of_shell(m, shell, &list);
    counts.vertices = (int)list.len;
    array_free(&list);
    for (size_t i = 0; i < s->faces.len; ++i) {
        const CadFace *face = cad_model_face(m, s->faces.items[i]);
        if (face == NULL) continue;
        counts.loops += (int)face->loops.len;
        for (size_t j = 0; j < face->loops.len; ++j) {
            const CadLoop *loop = cad_model_loop(m, face->loops.items[j]);
            if (loop != NULL && !loop->is_outer) ++counts.holes;
        }
    }
    return counts;
}

CadTopologyCounts cad_model_counts_of_body(const CadModel *m, CadEntityId body) {
    CadTopologyCounts counts = {0, 0, 0, 0, 0, 0};
    const CadBody *b = cad_model_body(m, body);
    if (b == NULL) return counts;
    for (size_t i = 0; i < b->shells.len; ++i) {
        const CadTopologyCounts shell_counts = cad_model_counts_of_shell(m, b->shells.items[i]);
        counts.vertices += shell_counts.vertices;
        counts.edges += shell_counts.edges;
        counts.faces += shell_counts.faces;
        counts.loops += shell_counts.loops;
        counts.shells += shell_counts.shells;
        counts.holes += shell_counts.holes;
    }
    return counts;
}

static CadVec3 origin(void) { return cad_v3(0.0, 0.0, 0.0); }

CadVec3 cad_model_edge_point(const CadModel *m, CadEntityId edge, double t) {
    const CadEdge *e = cad_model_edge(m, edge);
    if (e == NULL) return origin();
    const CadCurve3 *curve = cad_model_curve_at(m, e->curve);
    if (curve == NULL) return origin();
    return cad_curve3_point(curve, t);
}

CadVec3 cad_model_edge_start_point(const CadModel *m, CadEntityId edge) {
    const CadEdge *e = cad_model_edge(m, edge);
    return e != NULL ? cad_model_edge_point(m, edge, e->t_start) : origin();
}

CadVec3 cad_model_edge_end_point(const CadModel *m, CadEntityId edge) {
    const CadEdge *e = cad_model_edge(m, edge);
    return e != NULL ? cad_model_edge_point(m, edge, e->t_end) : origin();
}

CadVec3 cad_model_coedge_start_point(const CadModel *m, CadEntityId coedge) {
    const CadCoEdge *c = cad_model_coedge(m, coedge);
    if (c == NULL) return origin();
    return c->orientation == CAD_FORWARD ? cad_model_edge_start_point(m, c->edge)
                                         : cad_model_edge_end_point(m, c->edge);
}

CadVec3 cad_model_coedge_end_point(const CadModel *m, CadEntityId coedge) {
    const CadCoEdge *c = cad_model_coedge(m, coedge);
    if (c == NULL) return origin();
    return c->orientation == CAD_FORWARD ? cad_model_edge_end_point(m, c->edge)
                                         : cad_model_edge_start_point(m, c->edge);
}

CadEntityId cad_model_coedge_start_vertex(const CadModel *m, CadEntityId coedge) {
    const CadCoEdge *c = cad_model_coedge(m, coedge);
    if (c == NULL) return CAD_NO_ENTITY;
    const CadEdge *e = cad_model_edge(m, c->edge);
    if (e == NULL) return CAD_NO_ENTITY;
    return c->orientation == CAD_FORWARD ? e->start_vertex : e->end_vertex;
}

CadEntityId cad_model_coedge_end_vertex(const CadModel *m, CadEntityId coedge) {
    const CadCoEdge *c = cad_model_coedge(m, coedge);
    if (c == NULL) return CAD_NO_ENTITY;
    const CadEdge *e = cad_model_edge(m, c->edge);
    if (e == NULL) return CAD_NO_ENTITY;
    return c->orientation == CAD_FORWARD ? e->end_vertex : e->start_vertex;
}

CadVec3 cad_model_face_normal(const CadModel *m, CadEntityId face, double u, double v) {
    const CadFace *f = cad_model_face(m, face);
    if (f == NULL) return origin();
    const CadSurface *surface = cad_model_surface_at(m, f->surface);
    if (surface == NULL) return origin();
    const CadVec3 normal = cad_surface_normal(surface, u, v);
    return f->orientation == CAD_FORWARD ? normal : cad_v3_neg(normal);
}

CadBox3 cad_model_bounds_of_face(const CadModel *m, CadEntityId face) {
    const CadFace *f = cad_model_face(m, face);
    if (f == NULL) return cad_box3_empty();
    const CadSurface *surface = cad_model_surface_at(m, f->surface);
    return surface != NULL ? cad_surface_bounds(surface) : cad_box3_empty();
}

CadBox3 cad_model_bounds(const CadModel *m) {
    CadBox3 box = cad_box3_empty();
    for (size_t i = 0; i < m->vertices.len; ++i) cad_box3_expand(&box, m->vertices.items[i].point);
    // Vertices alone miss a face that bulges past them -- a cylinder's
    // tube reaches further than its seam vertices do -- so every face's
    // own bound is folded in as well.
    for (size_t i = 0; i < m->faces.len; ++i) {
        const CadSurface *surface = cad_model_surface_at(m, m->faces.items[i].surface);
        if (surface != NULL) {
            const CadBox3 b = cad_surface_bounds(surface);
            cad_box3_expand_box(&box, &b);
        }
    }
    return box;
}

// ---------------------------------------------------------------------
// Growing an existing model
// ---------------------------------------------------------------------

CadModelSizes cad_model_sizes(const CadModel *m) {
    CadModelSizes s;
    s.vertices = m->vertices.len;
    s.edges = m->edges.len;
    s.coedges = m->coedges.len;
    s.loops = m->loops.len;
    s.faces = m->faces.len;
    s.shells = m->shells.len;
    s.bodies = m->bodies.len;
    s.curves = m->curves.len;
    s.surfaces = m->surfaces.len;
    s.pcurves = m->pcurves.len;
    return s;
}

void cad_model_truncate(CadModel *m, const CadModelSizes *s) {
    if (m->vertices.len > s->vertices) m->vertices.len = s->vertices;
    if (m->edges.len > s->edges) m->edges.len = s->edges;
    if (m->coedges.len > s->coedges) m->coedges.len = s->coedges;
    while (m->loops.len > s->loops) cad_loop_free(&m->loops.items[--m->loops.len]);
    while (m->faces.len > s->faces) cad_face_free(&m->faces.items[--m->faces.len]);
    while (m->shells.len > s->shells) cad_shell_free(&m->shells.items[--m->shells.len]);
    while (m->bodies.len > s->bodies) cad_body_free(&m->bodies.items[--m->bodies.len]);
    while (m->curves.len > s->curves) free_curve(m->curves.items[--m->curves.len]);
    while (m->surfaces.len > s->surfaces) free_surface(m->surfaces.items[--m->surfaces.len]);
    while (m->pcurves.len > s->pcurves) free_curve(m->pcurves.items[--m->pcurves.len]);
}

// ---------------------------------------------------------------------
// Primitives
// ---------------------------------------------------------------------

// Find-or-create an edge between two vertices along a straight line. Box
// faces share every edge with a neighbour, and creating it twice would
// produce a non-manifold model that looks fine until the validity
// checker counts coedges per edge. Keyed by the unordered vertex pair.
typedef struct EdgeCache {
    CadModel *model;
    CadEntityId lo[12], hi[12], edge[12];
    int count;
} EdgeCache;

static CadEntityId line_edge(EdgeCache *cache, CadEntityId a, CadEntityId b) {
    const CadEntityId lo = a < b ? a : b, hi = a < b ? b : a;
    for (int i = 0; i < cache->count; ++i)
        if (cache->lo[i] == lo && cache->hi[i] == hi) return cache->edge[i];
    CadModel *model = cache->model;
    const CadVec3 pa = cad_model_vertex(model, a)->point;
    const CadVec3 pb = cad_model_vertex(model, b)->point;
    const int curve = cad_model_add_curve(model, cad_line3_from_points(pa, pb));
    const CadEntityId edge = cad_model_add_edge(model, curve, a, b, 0.0, 1.0, 1e-7);
    cache->lo[cache->count] = lo;
    cache->hi[cache->count] = hi;
    cache->edge[cache->count] = edge;
    ++cache->count;
    return edge;
}

// Was the cached edge created with `from` as its start? Tells a caller
// which orientation its coedge needs.
static CadOrientation orientation_for(const CadModel *model, CadEntityId edge, CadEntityId from) {
    const CadEdge *e = cad_model_edge(model, edge);
    return (e != NULL && e->start_vertex == from) ? CAD_FORWARD : CAD_REVERSED;
}

bool cad_make_box(CadVec3 min_corner, CadVec3 size, CadModel *model, CadEntityId *out_body) {
    if (!(size.x > 0.0 && size.y > 0.0 && size.z > 0.0)) return false;
    const CadVec3 max_corner = cad_v3_add(min_corner, size);

    // Corner indexing: bit 0 is x, bit 1 is y, bit 2 is z.
    CadEntityId corner[8];
    for (int i = 0; i < 8; ++i) {
        const CadVec3 p = cad_v3((i & 1) ? max_corner.x : min_corner.x, (i & 2) ? max_corner.y : min_corner.y,
                                 (i & 4) ? max_corner.z : min_corner.z);
        corner[i] = cad_model_add_vertex(model, p, 1e-7);
    }

    EdgeCache edges;
    edges.model = model;
    edges.count = 0;
    CadEntityId face_ids[6];

    // Each face is given axes whose cross product is already the *outward*
    // normal, so every face's orientation is FORWARD and the model never
    // has to reason about a flipped surface. The four corners are listed
    // counter-clockwise in that face's own (u,v), which is what makes the
    // loop an outer boundary rather than a hole.
    typedef struct FaceSpec {
        CadVec3 origin;
        CadVec3 x_axis;
        CadVec3 y_axis;
        double width;
        double height;
        int corners[4];
        const char *name;
    } FaceSpec;
    const FaceSpec specs[6] = {
        // x = min: outward -x, so (y cross z) reversed -> axes (z, y).
        {min_corner, {0, 0, 1}, {0, 1, 0}, size.z, size.y, {0, 4, 6, 2}, "x_min"},
        // x = max: outward +x -> axes (y, z).
        {{max_corner.x, min_corner.y, min_corner.z}, {0, 1, 0}, {0, 0, 1}, size.y, size.z, {1, 3, 7, 5}, "x_max"},
        // y = min: outward -y -> axes (x, z).
        {min_corner, {1, 0, 0}, {0, 0, 1}, size.x, size.z, {0, 1, 5, 4}, "y_min"},
        // y = max: outward +y -> axes (z, x).
        {{min_corner.x, max_corner.y, min_corner.z}, {0, 0, 1}, {1, 0, 0}, size.z, size.x, {2, 6, 7, 3}, "y_max"},
        // z = min: outward -z -> axes (y, x).
        {min_corner, {0, 1, 0}, {1, 0, 0}, size.y, size.x, {0, 2, 3, 1}, "z_min"},
        // z = max: outward +z -> axes (x, y).
        {{min_corner.x, min_corner.y, max_corner.z}, {1, 0, 0}, {0, 1, 0}, size.x, size.y, {4, 5, 7, 6}, "z_max"},
    };

    for (int k = 0; k < 6; ++k) {
        const FaceSpec *spec = &specs[k];
        const int surface = cad_model_add_surface(
            model, cad_plane_surface_make(spec->origin, spec->x_axis, spec->y_axis, 0.0, spec->width, 0.0,
                                          spec->height));
        CadEntityId coedges[4];
        for (int i = 0; i < 4; ++i) {
            const CadEntityId from = corner[spec->corners[i]];
            const CadEntityId to = corner[spec->corners[(i + 1) % 4]];
            const CadEntityId edge = line_edge(&edges, from, to);
            coedges[i] = cad_model_add_coedge(model, edge, orientation_for(model, edge, from), -1);
        }
        const CadEntityId loop = cad_model_add_loop(model, coedges, 4, true);
        face_ids[k] = cad_model_add_face(model, surface, CAD_FORWARD, &loop, 1, spec->name, 1e-7);
    }

    const CadEntityId shell = cad_model_add_shell(model, face_ids, 6, true);
    *out_body = cad_model_add_body(model, &shell, 1, "box");
    return true;
}

bool cad_make_cylinder(CadVec3 base_center, CadVec3 axis_in, double radius, double height, CadModel *model,
                       CadEntityId *out_body) {
    if (!(radius > 0.0 && height > 0.0)) return false;
    const CadVec3 axis = cad_v3_normalized(axis_in);
    const CadVec3 x_axis = cad_vec3_any_perpendicular(axis);
    const CadVec3 y_axis = cad_v3_cross(axis, x_axis);
    const CadVec3 top_center = cad_v3_add(base_center, cad_v3_scale(axis, height));
    const CadVec3 rim = cad_v3_scale(x_axis, radius);

    // Two vertices, both on the seam: where it meets the bottom rim and
    // where it meets the top rim.
    const CadEntityId bottom_seam = cad_model_add_vertex(model, cad_v3_add(base_center, rim), 1e-7);
    const CadEntityId top_seam = cad_model_add_vertex(model, cad_v3_add(top_center, rim), 1e-7);

    const int bottom_circle_curve =
        cad_model_add_curve(model, cad_circle3_make(base_center, x_axis, y_axis, radius, 0.0, CAD_TWO_PI));
    const int top_circle_curve =
        cad_model_add_curve(model, cad_circle3_make(top_center, x_axis, y_axis, radius, 0.0, CAD_TWO_PI));
    const int seam_curve = cad_model_add_curve(
        model, cad_line3_from_points(cad_v3_add(base_center, rim), cad_v3_add(top_center, rim)));

    // Both circular edges are *closed*: they start and end at the same
    // seam vertex, having gone all the way round.
    const CadEntityId bottom_edge =
        cad_model_add_edge(model, bottom_circle_curve, bottom_seam, bottom_seam, 0.0, CAD_TWO_PI, 1e-7);
    const CadEntityId top_edge = cad_model_add_edge(model, top_circle_curve, top_seam, top_seam, 0.0, CAD_TWO_PI, 1e-7);
    const CadEntityId seam_edge = cad_model_add_edge(model, seam_curve, bottom_seam, top_seam, 0.0, 1.0, 1e-7);

    // The tube. Its parameter rectangle is [0, 2pi] x [0, height], and the
    // loop walks that rectangle counter-clockwise: along the bottom in
    // +u, up the seam at u = 2pi, back along the top in -u, and down the
    // seam again at u = 0. The two seam coedges are the same edge used
    // twice by one loop, which is exactly what a seam is.
    const int tube_surface = cad_model_add_surface(
        model, cad_cylinder_surface_make(base_center, x_axis, axis, radius, 0.0, CAD_TWO_PI, 0.0, height));
    CadEntityId tube_coedges[4];
    tube_coedges[0] = cad_model_add_coedge(model, bottom_edge, CAD_FORWARD, -1);
    tube_coedges[1] = cad_model_add_coedge(model, seam_edge, CAD_FORWARD, -1);
    tube_coedges[2] = cad_model_add_coedge(model, top_edge, CAD_REVERSED, -1);
    tube_coedges[3] = cad_model_add_coedge(model, seam_edge, CAD_REVERSED, -1);
    const CadEntityId tube_loop = cad_model_add_loop(model, tube_coedges, 4, true);
    const CadEntityId tube_face = cad_model_add_face(model, tube_surface, CAD_FORWARD, &tube_loop, 1, "side", 1e-7);

    // The caps. Each is a plane whose parameter rectangle comfortably
    // contains the disc; the loop is the rim. The plane's axes are chosen
    // so its normal already points out of the solid.
    const int bottom_surface = cad_model_add_surface(
        model, cad_plane_surface_make(base_center, y_axis, x_axis, -radius * 1.5, radius * 1.5, -radius * 1.5,
                                      radius * 1.5));
    const CadEntityId bottom_coedge = cad_model_add_coedge(model, bottom_edge, CAD_REVERSED, -1);
    const CadEntityId bottom_loop = cad_model_add_loop(model, &bottom_coedge, 1, true);
    const CadEntityId bottom_face =
        cad_model_add_face(model, bottom_surface, CAD_FORWARD, &bottom_loop, 1, "bottom", 1e-7);

    const int top_surface = cad_model_add_surface(
        model, cad_plane_surface_make(top_center, x_axis, y_axis, -radius * 1.5, radius * 1.5, -radius * 1.5,
                                      radius * 1.5));
    const CadEntityId top_coedge = cad_model_add_coedge(model, top_edge, CAD_FORWARD, -1);
    const CadEntityId top_loop = cad_model_add_loop(model, &top_coedge, 1, true);
    const CadEntityId top_face = cad_model_add_face(model, top_surface, CAD_FORWARD, &top_loop, 1, "top", 1e-7);

    const CadEntityId faces[3] = {tube_face, bottom_face, top_face};
    const CadEntityId shell = cad_model_add_shell(model, faces, 3, true);
    *out_body = cad_model_add_body(model, &shell, 1, "cylinder");
    return true;
}

bool cad_make_sphere(CadVec3 center, double radius, CadModel *model, CadEntityId *out_body) {
    if (!(radius > 0.0)) return false;
    const CadVec3 axis = cad_v3(0.0, 0.0, 1.0);
    const CadVec3 x_axis = cad_v3(1.0, 0.0, 0.0);

    // The two poles. These are genuine singular points of the surface --
    // the normal is undefined there and every longitude meets -- but they
    // are ordinary vertices as far as the topology is concerned.
    const CadEntityId south = cad_model_add_vertex(model, cad_v3_sub(center, cad_v3_scale(axis, radius)), 1e-7);
    const CadEntityId north = cad_model_add_vertex(model, cad_v3_add(center, cad_v3_scale(axis, radius)), 1e-7);

    // The seam: the meridian at longitude u = 0, running south pole to
    // north pole. It has to be at u = 0 specifically, not at some
    // arbitrary longitude -- the face is the whole parameter rectangle
    // [0, 2pi] x [-pi/2, pi/2], so its boundary is at u = 0 and u = 2pi,
    // and a seam anywhere else would not bound the face at all.
    //
    // The sphere's point at (0, v) is centre + r*cos(v)*x_axis +
    // r*sin(v)*axis, so as a circle the meridian's own frame is
    // (x_axis, axis) swept from -pi/2 to +pi/2 -- which makes its
    // parameter equal to the latitude v, a correspondence the p-curve
    // construction then gets for free.
    const int seam_curve =
        cad_model_add_curve(model, cad_circle3_make(center, x_axis, axis, radius, -CAD_HALF_PI, CAD_HALF_PI));
    const CadEntityId seam_edge = cad_model_add_edge(model, seam_curve, south, north, -CAD_HALF_PI, CAD_HALF_PI, 1e-7);

    const int surface = cad_model_add_surface(
        model, cad_sphere_surface_make(center, radius, x_axis, axis, 0.0, CAD_TWO_PI, -CAD_HALF_PI, CAD_HALF_PI));
    // The loop is the seam used twice. The two pole "sides" of the
    // parameter rectangle are degenerate -- they collapse to a point --
    // so they contribute no coedge, which is the standard way to close a
    // spherical face and is what makes V - E + F come out at 2.
    CadEntityId coedges[2];
    coedges[0] = cad_model_add_coedge(model, seam_edge, CAD_FORWARD, -1);
    coedges[1] = cad_model_add_coedge(model, seam_edge, CAD_REVERSED, -1);
    const CadEntityId loop = cad_model_add_loop(model, coedges, 2, true);
    const CadEntityId face = cad_model_add_face(model, surface, CAD_FORWARD, &loop, 1, "sphere", 1e-7);
    const CadEntityId shell = cad_model_add_shell(model, &face, 1, true);
    *out_body = cad_model_add_body(model, &shell, 1, "sphere");
    return true;
}

bool cad_make_torus(CadVec3 center, CadVec3 axis_in, double major_radius, double minor_radius, CadModel *model,
                    CadEntityId *out_body) {
    if (!(major_radius > minor_radius && minor_radius > 0.0)) return false;
    const CadVec3 axis = cad_v3_normalized(axis_in);
    const CadVec3 x_axis = cad_vec3_any_perpendicular(axis);
    const CadVec3 y_axis = cad_v3_cross(axis, x_axis);

    // One vertex, where the two seams cross.
    const CadVec3 seam_point = cad_v3_add(center, cad_v3_scale(x_axis, major_radius + minor_radius));
    const CadEntityId vertex = cad_model_add_vertex(model, seam_point, 1e-7);

    // Seam A: around the tube, at u = 0. Seam B: around the axis, at
    // v = 0 (the outer equator).
    const CadVec3 tube_center = cad_v3_add(center, cad_v3_scale(x_axis, major_radius));
    const int tube_curve =
        cad_model_add_curve(model, cad_circle3_make(tube_center, x_axis, axis, minor_radius, 0.0, CAD_TWO_PI));
    const int equator_curve = cad_model_add_curve(
        model, cad_circle3_make(center, x_axis, y_axis, major_radius + minor_radius, 0.0, CAD_TWO_PI));
    const CadEntityId tube_edge = cad_model_add_edge(model, tube_curve, vertex, vertex, 0.0, CAD_TWO_PI, 1e-7);
    const CadEntityId equator_edge = cad_model_add_edge(model, equator_curve, vertex, vertex, 0.0, CAD_TWO_PI, 1e-7);

    const int surface = cad_model_add_surface(
        model, cad_torus_surface_make(center, x_axis, axis, major_radius, minor_radius, 0.0, CAD_TWO_PI, 0.0,
                                      CAD_TWO_PI));
    // The parameter rectangle walked counter-clockwise, with both pairs
    // of sides being seams: along v = 0 in +u, around the tube at
    // u = 2pi in +v, back along v = 2pi in -u, and around the tube again
    // at u = 0 in -v.
    CadEntityId coedges[4];
    coedges[0] = cad_model_add_coedge(model, equator_edge, CAD_FORWARD, -1);
    coedges[1] = cad_model_add_coedge(model, tube_edge, CAD_FORWARD, -1);
    coedges[2] = cad_model_add_coedge(model, equator_edge, CAD_REVERSED, -1);
    coedges[3] = cad_model_add_coedge(model, tube_edge, CAD_REVERSED, -1);
    const CadEntityId loop = cad_model_add_loop(model, coedges, 4, true);
    const CadEntityId face = cad_model_add_face(model, surface, CAD_FORWARD, &loop, 1, "torus", 1e-7);
    const CadEntityId shell = cad_model_add_shell(model, &face, 1, true);
    *out_body = cad_model_add_body(model, &shell, 1, "torus");
    return true;
}
