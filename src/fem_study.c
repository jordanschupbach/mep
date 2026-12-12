#include "fem_study.h"

#include "fem_solve.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/sort.h"

static int imin(int a, int b) { return (b < a) ? b : a; }
static int imax(int a, int b) { return (a < b) ? b : a; }

// ---------------------------------------------------------------------
// A map from node index to a value, iterated in key order: what HEAD's
// std::map<int, T> was. Keys in [0, dense_limit) live in a dense table,
// the rest (negative, or implausibly large) in a sorted side table, so a
// mesh-sized map is O(1) per lookup and nothing ever allocates by a
// garbage index.
// ---------------------------------------------------------------------

typedef struct NodeMap {
    size_t value_size;
    size_t dense_limit;
    unsigned char *dense;  // dense_len values
    bool *present;         // dense_len flags
    size_t dense_len;
    int *side_keys;  // sorted
    unsigned char *side_values;
    size_t side_len, side_cap;
} NodeMap;

static void node_map_init(NodeMap *m, size_t value_size, size_t dense_limit) {
    memset(m, 0, sizeof *m);
    m->value_size = value_size;
    m->dense_limit = dense_limit;
}

static void node_map_free(NodeMap *m) {
    free(m->dense);
    free(m->present);
    free(m->side_keys);
    free(m->side_values);
    memset(m, 0, sizeof *m);
}

// The value for `key`, inserted zeroed (and reported through *inserted)
// if absent -- std::map::operator[].
static void *node_map_at(NodeMap *m, int key, bool *inserted) {
    *inserted = false;
    if (key >= 0 && (size_t)key < m->dense_limit) {
        const size_t k = (size_t)key;
        if (k >= m->dense_len) {
            size_t len = m->dense_len ? m->dense_len : 64;
            while (len <= k) len *= 2;
            if (len > m->dense_limit) len = m->dense_limit;
            m->dense = realloc(m->dense, len * m->value_size);
            m->present = realloc(m->present, len * sizeof *m->present);
            memset(m->dense + m->dense_len * m->value_size, 0, (len - m->dense_len) * m->value_size);
            memset(m->present + m->dense_len, 0, (len - m->dense_len) * sizeof *m->present);
            m->dense_len = len;
        }
        if (!m->present[k]) {
            m->present[k] = true;
            *inserted = true;
        }
        return m->dense + k * m->value_size;
    }
    size_t lo = 0, hi = m->side_len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (m->side_keys[mid] < key) lo = mid + 1;
        else hi = mid;
    }
    if (lo < m->side_len && m->side_keys[lo] == key) return m->side_values + lo * m->value_size;
    if (m->side_len == m->side_cap) {
        m->side_cap = m->side_cap ? m->side_cap * 2 : 8;
        m->side_keys = realloc(m->side_keys, m->side_cap * sizeof *m->side_keys);
        m->side_values = realloc(m->side_values, m->side_cap * m->value_size);
    }
    memmove(m->side_keys + lo + 1, m->side_keys + lo, (m->side_len - lo) * sizeof *m->side_keys);
    memmove(m->side_values + (lo + 1) * m->value_size, m->side_values + lo * m->value_size,
            (m->side_len - lo) * m->value_size);
    m->side_keys[lo] = key;
    memset(m->side_values + lo * m->value_size, 0, m->value_size);
    m->side_len++;
    *inserted = true;
    return m->side_values + lo * m->value_size;
}

typedef void (*NodeMapVisit)(int key, const void *value, void *ctx);

// Every entry in increasing key order.
static void node_map_each(const NodeMap *m, NodeMapVisit visit, void *ctx) {
    size_t s = 0;
    while (s < m->side_len && m->side_keys[s] < 0) {
        visit(m->side_keys[s], m->side_values + s * m->value_size, ctx);
        ++s;
    }
    for (size_t k = 0; k < m->dense_len; ++k) {
        if (m->present[k]) visit((int)k, m->dense + k * m->value_size, ctx);
    }
    for (; s < m->side_len; ++s) visit(m->side_keys[s], m->side_values + s * m->value_size, ctx);
}

// Room for any node index a mesh of this size names, and then some.
static size_t dense_limit_for(const FemVolumeMesh *mesh) { return 4 * mesh->nodes.len + 1024; }

static void add_vec(NodeMap *m, int key, CadVec3 v) {
    bool inserted = false;
    CadVec3 *at = node_map_at(m, key, &inserted);
    *at = cad_v3_add(*at, v);
}

static void push_load(int key, const void *value, void *ctx) {
    const FemNodalLoad load = {key, *(const CadVec3 *)value};
    array_push((FemNodalLoads *)ctx, load);
}

// The area element of a surface patch embedded in three dimensions: the
// cross product of the two tangents, whose length is the area scaling
// and whose direction is the outward normal.
//
// fem_elem.h's fem_element_jacobian cannot answer this -- it maps a
// two-dimensional element in a plane, where the third coordinate does not
// exist. A triangle of a mesh's boundary lives in three dimensions and
// its Jacobian is not square.
static CadVec3 surface_normal_at(FemElementShape shape, const CadVec3 *nodes, const double *dn) {
    CadVec3 along_u = {0.0, 0.0, 0.0};
    CadVec3 along_v = {0.0, 0.0, 0.0};
    const int count = fem_element_node_count(shape);
    for (int a = 0; a < count; ++a) {
        along_u = cad_v3_add(along_u, cad_v3_scale(nodes[a], dn[a * 3 + 0]));
        along_v = cad_v3_add(along_v, cad_v3_scale(nodes[a], dn[a * 3 + 1]));
    }
    return cad_v3_cross(along_u, along_v);
}

// Every boundary patch of the mesh that lies on one CAD face, as node
// index lists -- flat in `out`, `*stride` to a patch -- with the element
// shape they are.
static bool patches_on_face(const FemVolumeMesh *mesh, CadEntityId face, FemElementShape *shape, size_t *stride,
                            FemInts *out) {
    array_clear(out);
    if (mesh->boundary_quads.len != 0) {
        *shape = FEM_SHAPE_QUAD4;
        *stride = 4;
        for (size_t i = 0; i < mesh->boundary_quads.len; ++i) {
            const FemSurfaceQuad *quad = &mesh->boundary_quads.items[i];
            if (quad->face != face) continue;
            array_push(out, quad->a);
            array_push(out, quad->b);
            array_push(out, quad->c);
            array_push(out, quad->d);
        }
        return out->len != 0;
    }
    if (mesh->boundary6.len != 0 && mesh->boundary6.len == mesh->boundary.len) {
        *shape = FEM_SHAPE_TRI6;
        *stride = 6;
        for (size_t i = 0; i < mesh->boundary.len; ++i) {
            if (mesh->boundary.items[i].face != face) continue;
            for (int k = 0; k < 6; ++k) array_push(out, mesh->boundary6.items[i].n[k]);
        }
        return out->len != 0;
    }
    *shape = FEM_SHAPE_TRI3;
    *stride = 3;
    for (size_t i = 0; i < mesh->boundary.len; ++i) {
        const FemSurfaceTriangle *t = &mesh->boundary.items[i];
        if (t->face != face) continue;
        array_push(out, t->a);
        array_push(out, t->b);
        array_push(out, t->c);
    }
    return out->len != 0;
}

static FemElementShape shape_of_tet(const FemVolumeMesh *mesh) {
    return mesh->tets10.len == 0 ? FEM_SHAPE_TET4 : FEM_SHAPE_TET10;
}

// --- Materials ------------------------------------------------------------

void fem_material_curve_free(FemMaterialCurve *c) { array_free(c); }

void fem_material_curve_constant(double value, FemMaterialCurve *out) {
    array_free(out);
    const FemCurvePoint p = {0.0, value};
    array_push(out, p);
}

static FemMaterialCurve curve_copy(const FemMaterialCurve *c) {
    FemMaterialCurve out = {NULL, 0, 0};
    array_reserve(&out, c->len + 1);
    if (c->len) memcpy(out.items, c->items, c->len * sizeof *out.items);
    out.len = c->len;
    return out;
}

double fem_material_curve_at(const FemMaterialCurve *c, double temperature) {
    const FemCurvePoint *points = c->items;
    const size_t n = c->len;
    if (n == 0) return 0.0;
    if (n == 1 || temperature <= points[0].temperature) return points[0].value;
    if (temperature >= points[n - 1].temperature) return points[n - 1].value;
    for (size_t i = 1; i < n; ++i) {
        if (temperature > points[i].temperature) continue;
        const double span = points[i].temperature - points[i - 1].temperature;
        if (!(span > 0.0)) return points[i].value;
        const double fraction = (temperature - points[i - 1].temperature) / span;
        return points[i - 1].value + (points[i].value - points[i - 1].value) * fraction;
    }
    return points[n - 1].value;
}

double fem_material_curve_slope(const FemMaterialCurve *c, double temperature) {
    const FemCurvePoint *points = c->items;
    const size_t n = c->len;
    if (n < 2) return 0.0;
    if (temperature <= points[0].temperature) return 0.0;
    if (temperature >= points[n - 1].temperature) return 0.0;
    for (size_t i = 1; i < n; ++i) {
        if (temperature > points[i].temperature) continue;
        const double span = points[i].temperature - points[i - 1].temperature;
        if (!(span > 0.0)) return 0.0;
        return (points[i].value - points[i - 1].value) / span;
    }
    return 0.0;
}

bool fem_material_curve_is_valid(const FemMaterialCurve *c, Str *error) {
    if (c->len == 0) {
        str_set(error, sv_from_cstr("a material property needs at least one value"));
        return false;
    }
    for (size_t i = 1; i < c->len; ++i) {
        if (c->items[i].temperature > c->items[i - 1].temperature) continue;
        str_set(error, sv_from_cstr("a material property's table must be in increasing order of temperature"));
        return false;
    }
    return true;
}

void fem_study_material_init(FemStudyMaterial *m) {
    memset(m, 0, sizeof *m);
    m->name = str_from_cstr("material");
    m->kind = FEM_MATERIAL_ISOTROPIC;
    fem_material_curve_constant(210e9, &m->youngs_modulus);
    fem_material_curve_constant(0.3, &m->poissons_ratio);
    for (int i = 0; i < 3; ++i) {
        m->e[i] = 210e9;
        m->nu[i] = 0.3;
        m->g[i] = 80.77e9;
    }
    m->axis_x = cad_v3(1, 0, 0);
    m->axis_y = cad_v3(0, 1, 0);
    m->density = 7850.0;
    fem_material_curve_constant(1.2e-5, &m->thermal_expansion);
}

void fem_study_material_free(FemStudyMaterial *m) {
    str_free(&m->name);
    array_free(&m->youngs_modulus);
    array_free(&m->poissons_ratio);
    array_free(&m->thermal_expansion);
}

void fem_study_material_copy(FemStudyMaterial *dst, const FemStudyMaterial *src) {
    if (dst == src) return;
    FemStudyMaterial out = *src;
    out.name = str_from(str_view(&src->name));
    out.youngs_modulus = curve_copy(&src->youngs_modulus);
    out.poissons_ratio = curve_copy(&src->poissons_ratio);
    out.thermal_expansion = curve_copy(&src->thermal_expansion);
    fem_study_material_free(dst);
    *dst = out;
}

bool fem_study_material_as_isotropic(const FemStudyMaterial *m, double temperature, FemMaterial *out, Str *error) {
    if (m->kind != FEM_MATERIAL_ISOTROPIC) {
        str_set(error, str_view(&m->name));
        str_append_cstr(error,
                        " is orthotropic and cannot be reduced to one modulus and one Poisson's "
                        "ratio; an averaged orthotropic material is not any material");
        return false;
    }
    if (!fem_material_curve_is_valid(&m->youngs_modulus, error) ||
        !fem_material_curve_is_valid(&m->poissons_ratio, error)) {
        return false;
    }
    str_set(&out->name, str_view(&m->name));
    out->youngs_modulus = fem_material_curve_at(&m->youngs_modulus, temperature);
    out->poissons_ratio = fem_material_curve_at(&m->poissons_ratio, temperature);
    out->density = m->density;
    return fem_material_is_valid(out, error);
}

static void named_error(Str *error, const FemStudyMaterial *m, const char *what) {
    str_set(error, str_view(&m->name));
    str_append_cstr(error, what);
}

bool fem_study_material_constitutive_matrix(const FemStudyMaterial *m, double temperature, double out[6][6],
                                            Str *error) {
    for (int i = 0; i < 6; ++i) {
        for (int j = 0; j < 6; ++j) out[i][j] = 0.0;
    }
    if (m->kind == FEM_MATERIAL_ISOTROPIC) {
        FemMaterial isotropic;
        fem_material_init(&isotropic);
        const bool ok = fem_study_material_as_isotropic(m, temperature, &isotropic, error);
        if (ok) fem_constitutive_matrix(&isotropic, out);
        fem_material_free(&isotropic);
        return ok;
    }

    // BUILT AS A COMPLIANCE AND INVERTED, not written out as a stiffness.
    // The nine constants a person has are compliances -- a modulus is a
    // strain per stress and a Poisson's ratio is a strain ratio -- so the
    // compliance matrix is the one that can be filled in directly from
    // them, and every term of it is one input. The stiffness written out
    // in terms of the same nine has a shared denominator in every entry
    // and is a page of algebra with nowhere to check itself.
    //
    // It also makes the symmetry requirement checkable rather than
    // assumed: nu_ij/E_i = nu_ji/E_j is what makes the compliance
    // symmetric, and an inconsistent set of inputs shows up here as a
    // matrix that is not.
    for (int i = 0; i < 3; ++i) {
        if (m->e[i] > 0.0 && m->g[i] > 0.0) continue;
        named_error(error, m, " has a non-positive modulus");
        return false;
    }
    double compliance[6][6] = {{0}};
    // nu[0] = nu_xy, nu[1] = nu_yz, nu[2] = nu_zx.
    const double nu_xy = m->nu[0];
    const double nu_yz = m->nu[1];
    const double nu_zx = m->nu[2];
    compliance[0][0] = 1.0 / m->e[0];
    compliance[1][1] = 1.0 / m->e[1];
    compliance[2][2] = 1.0 / m->e[2];
    compliance[0][1] = -nu_xy / m->e[0];
    compliance[1][0] = compliance[0][1];
    compliance[1][2] = -nu_yz / m->e[1];
    compliance[2][1] = compliance[1][2];
    compliance[2][0] = -nu_zx / m->e[2];
    compliance[0][2] = compliance[2][0];
    compliance[3][3] = 1.0 / m->g[0];
    compliance[4][4] = 1.0 / m->g[1];
    compliance[5][5] = 1.0 / m->g[2];

    // Invert the 3x3 normal block by hand and the shear terms directly:
    // the matrix is block diagonal, so a general inversion would be
    // solving three trivial problems with one difficult routine.
    const double a = compliance[0][0];
    const double b = compliance[1][1];
    const double c = compliance[2][2];
    const double d = compliance[0][1];
    const double f = compliance[1][2];
    const double h = compliance[0][2];
    const double determinant = a * (b * c - f * f) - d * (d * c - f * h) + h * (d * f - b * h);
    if (!(fabs(determinant) > 0.0)) {
        named_error(error, m,
                    " has an inconsistent set of orthotropic constants: its compliance matrix "
                    "is singular, which means the moduli and Poisson's ratios do not describe "
                    "a stable material");
        return false;
    }
    out[0][0] = (b * c - f * f) / determinant;
    out[1][1] = (a * c - h * h) / determinant;
    out[2][2] = (a * b - d * d) / determinant;
    out[0][1] = (h * f - d * c) / determinant;
    out[1][0] = out[0][1];
    out[1][2] = (d * h - a * f) / determinant;
    out[2][1] = out[1][2];
    out[0][2] = (d * f - b * h) / determinant;
    out[2][0] = out[0][2];
    out[3][3] = m->g[0];
    out[4][4] = m->g[1];
    out[5][5] = m->g[2];

    // A stable material stores positive energy for any strain, so the
    // stiffness must be positive definite. The normal block's leading
    // minors are the cheap way to ask.
    if (!(out[0][0] > 0.0) || !(out[0][0] * out[1][1] - out[0][1] * out[0][1] > 0.0) || !(determinant * a > 0.0)) {
        named_error(error, m,
                    " has orthotropic constants that would store negative energy for some "
                    "strain, which no real material does; the usual cause is a Poisson's "
                    "ratio too large for the ratio of moduli it sits between");
        return false;
    }
    return true;
}

// --- Targets, supports, loads, studies --------------------------------------

void fem_target_init(FemTarget *t) {
    t->kind = FEM_TARGET_FACE;
    t->name = cad_entity_name_init();
    t->resolved = CAD_NO_ENTITY;
}

void fem_target_free(FemTarget *t) {
    cad_entity_name_free(&t->name);
    fem_target_init(t);
}

void fem_target_copy(FemTarget *dst, const FemTarget *src) {
    if (dst == src) return;
    FemTarget out = *src;
    out.name.role = str_from(str_view(&src->name.role));
    out.name.neighbour_features = (CadInts){NULL, 0, 0};
    array_reserve(&out.name.neighbour_features, src->name.neighbour_features.len + 1);
    if (src->name.neighbour_features.len) {
        memcpy(out.name.neighbour_features.items, src->name.neighbour_features.items,
               src->name.neighbour_features.len * sizeof(int));
    }
    out.name.neighbour_features.len = src->name.neighbour_features.len;
    fem_target_free(dst);
    *dst = out;
}

void fem_face_target(const CadModel *model, CadEntityId face, int generating_feature, FemTarget *out) {
    fem_target_free(out);
    out->kind = FEM_TARGET_FACE;
    const CadFace *found = cad_model_face(model, face);
    cad_entity_name_free(&out->name);
    out->name = cad_capture_face_name(model, face, generating_feature,
                                      sv_from_cstr(found != NULL && found->name != NULL ? found->name : ""));
}

void fem_edge_target(const CadModel *model, CadEntityId edge, int generating_feature, FemTarget *out) {
    fem_target_free(out);
    out->kind = FEM_TARGET_EDGE;
    cad_entity_name_free(&out->name);
    out->name = cad_capture_edge_name(model, edge, generating_feature, sv_from_cstr(""));
}

void fem_support_init(FemSupport *s) {
    s->label = str_from_cstr("support");
    fem_target_init(&s->where);
    for (int a = 0; a < 3; ++a) {
        s->fixed[a] = true;
        s->value[a] = 0.0;
    }
}

void fem_support_free(FemSupport *s) {
    str_free(&s->label);
    fem_target_free(&s->where);
}

void fem_load_init(FemLoad *l) {
    l->label = str_from_cstr("load");
    l->kind = FEM_LOAD_FORCE;
    fem_target_init(&l->where);
    l->vector = cad_v3(0, 0, 0);
    l->magnitude = 0.0;
}

void fem_load_free(FemLoad *l) {
    str_free(&l->label);
    fem_target_free(&l->where);
}

void fem_study_init(FemStudy *s) {
    memset(s, 0, sizeof *s);
    s->name = str_from_cstr("study");
    s->temperature = 20.0;
    s->reference_temperature = 20.0;
}

void fem_study_free(FemStudy *s) {
    str_free(&s->name);
    for (size_t i = 0; i < s->materials.len; ++i) fem_study_material_free(&s->materials.items[i]);
    array_free(&s->materials);
    array_free(&s->sections);
    for (size_t i = 0; i < s->supports.len; ++i) fem_support_free(&s->supports.items[i]);
    array_free(&s->supports);
    for (size_t i = 0; i < s->loads.len; ++i) fem_load_free(&s->loads.items[i]);
    array_free(&s->loads);
    // Empty, holding nothing (fem_study_init would allocate the name).
    memset(s, 0, sizeof *s);
    s->temperature = 20.0;
    s->reference_temperature = 20.0;
}

// --- The analysis model ------------------------------------------------------

void fem_bound_element_free(FemBoundElement *e) { array_free(&e->nodes); }

void fem_analysis_model_init(FemAnalysisModel *m) {
    memset(m, 0, sizeof *m);
    m->temperature = 20.0;
    m->reference_temperature = 20.0;
}

void fem_analysis_model_free(FemAnalysisModel *m) {
    if (m->nodes.cap) array_free(&m->nodes);
    for (size_t i = 0; i < m->elements.len && m->elements.cap; ++i) fem_bound_element_free(&m->elements.items[i]);
    if (m->elements.cap) array_free(&m->elements);
    for (size_t i = 0; i < m->materials.len && m->materials.cap; ++i) fem_study_material_free(&m->materials.items[i]);
    if (m->materials.cap) array_free(&m->materials);
    if (m->constraints.cap) array_free(&m->constraints);
    if (m->loads.cap) array_free(&m->loads);
    if (m->node_temperature.cap) array_free(&m->node_temperature);
    fem_analysis_model_init(m);
}

double fem_analysis_model_mean_temperature(const FemAnalysisModel *m, const int *nodes, size_t count) {
    if (m->node_temperature.len == 0 || count == 0) return m->temperature;
    double total = 0.0;
    for (size_t i = 0; i < count; ++i) {
        const int node = nodes[i];
        if (node < 0 || node >= (int)m->node_temperature.len) return m->temperature;
        total += m->node_temperature.items[node];
    }
    return total / (double)count;
}

int fem_analysis_model_node_count(const FemAnalysisModel *m) { return (int)m->nodes.len; }
int fem_analysis_model_element_count(const FemAnalysisModel *m) { return (int)m->elements.len; }

CadVec3 fem_analysis_model_total_load(const FemAnalysisModel *m) {
    CadVec3 total = {0.0, 0.0, 0.0};
    for (size_t i = 0; i < m->loads.len; ++i) total = cad_v3_add(total, m->loads.items[i].force);
    return total;
}

void fem_bind_report_init(FemBindReport *r) {
    memset(r, 0, sizeof *r);
    str_init(&r->error);
}

void fem_bind_report_free(FemBindReport *r) {
    str_free(&r->error);
    strlist_free(&r->warnings);
    for (size_t i = 0; i < r->conditions.len; ++i) {
        str_free(&r->conditions.items[i].label);
        str_free(&r->conditions.items[i].explanation);
    }
    array_free(&r->conditions);
    fem_bind_report_init(r);
}

// --- Selecting nodes -------------------------------------------------------

static int cmp_int(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

void fem_nodes_on_face(const FemVolumeMesh *mesh, CadEntityId face, FemInts *out) {
    FemElementShape shape = FEM_SHAPE_TRI3;
    size_t stride = 3;
    array_clear(out);
    patches_on_face(mesh, face, &shape, &stride, out);
    // The set of them, in order.
    sort_stable(out->items, out->len, sizeof(int), cmp_int, NULL);
    size_t kept = 0;
    for (size_t i = 0; i < out->len; ++i) {
        if (kept > 0 && out->items[kept - 1] == out->items[i]) continue;
        out->items[kept++] = out->items[i];
    }
    out->len = kept;
}

void fem_nodes_on_edge(const FemVolumeMesh *mesh, CadEntityId edge, FemInts *out) {
    array_clear(out);
    for (size_t i = 0; i < mesh->provenance.len; ++i) {
        if (mesh->provenance.items[i].edge == edge) array_push(out, (int)i);
    }
}

// --- Consistent loads ------------------------------------------------------

bool fem_face_traction(const FemVolumeMesh *mesh, CadEntityId face, CadVec3 traction, double pressure,
                       FemNodalLoads *out, double *out_area, Str *error) {
    array_clear(out);
    *out_area = 0.0;
    FemElementShape shape = FEM_SHAPE_TRI3;
    size_t stride = 3;
    FemInts patches = {NULL, 0, 0};
    if (!patches_on_face(mesh, face, &shape, &stride, &patches)) {
        array_free(&patches);
        str_set(error, sv_from_cstr("no part of the mesh's boundary lies on that face"));
        return false;
    }
    FemQuadraturePoints rule = {NULL, 0, 0};
    // One degree above what the shape functions need, since the traction
    // is constant but the area element of a curved patch is not.
    if (!fem_quadrature(shape, fem_element_dimension(shape) == 2 ? 4 : 2, &rule, error)) {
        array_free(&patches);
        array_free(&rule);
        return false;
    }

    NodeMap accumulated;
    node_map_init(&accumulated, sizeof(CadVec3), dense_limit_for(mesh));
    CadDoubles n = {NULL, 0, 0};
    CadDoubles dn = {NULL, 0, 0};
    CadVec3 corner[6];
    for (size_t p = 0; p + stride <= patches.len; p += stride) {
        const int *patch = patches.items + p;
        for (size_t k = 0; k < stride; ++k) corner[k] = mesh->nodes.items[patch[k]];
        for (size_t q = 0; q < rule.len; ++q) {
            const FemQuadraturePoint *point = &rule.items[q];
            fem_shape_functions(shape, point->at, &n, &dn);
            const CadVec3 cross = surface_normal_at(shape, corner, dn.items);
            const double area = cad_v3_length(cross);
            if (!(area > 0.0)) continue;
            *out_area += area * point->weight;
            // A pressure acts along the inward normal; the boundary is
            // wound outwards, so that is the cross product negated.
            const CadVec3 applied = cad_v3_add(traction, cad_v3_scale(cross, -pressure / area));
            for (size_t a = 0; a < stride; ++a) {
                add_vec(&accumulated, patch[a], cad_v3_scale(applied, n.items[a] * area * point->weight));
            }
        }
    }
    node_map_each(&accumulated, push_load, out);
    node_map_free(&accumulated);
    array_free(&patches);
    array_free(&rule);
    array_free(&n);
    array_free(&dn);
    return true;
}

// --- Binding ---------------------------------------------------------------

static void push_constraint(int key, const void *value, void *ctx) {
    (void)key;
    array_push((FemConstraints *)ctx, *(const FemConstraint *)value);
}

// A condition being bound: its strings are owned until it is pushed.
static FemBoundCondition condition_new(const Str *label) {
    FemBoundCondition c;
    memset(&c, 0, sizeof c);
    c.label = str_from(str_view(label));
    c.status = CAD_LOST;
    c.entity = CAD_NO_ENTITY;
    str_init(&c.explanation);
    return c;
}

// Resolves one target and says what happened.
static bool resolve(const CadModel *model, const FemTarget *target, const FemBindOptions *options,
                    FemBoundCondition *condition, FemBindReport *report) {
    CadResolveResult result;
    memset(&result, 0, sizeof result);
    if (target->kind == FEM_TARGET_FACE) cad_resolve_face(model, &target->name, &options->naming, &result);
    else cad_resolve_edge(model, &target->name, &options->naming, &result);
    condition->status = result.status;
    condition->entity = result.entity;
    str_set(&condition->explanation, str_view(&result.explanation));
    switch (result.status) {
        case CAD_RESOLVED: ++report->resolved; break;
        case CAD_AMBIGUOUS: ++report->ambiguous; break;
        case CAD_LOST: ++report->lost; break;
    }
    const bool resolved = result.status == CAD_RESOLVED;
    cad_resolve_result_free(&result);
    return resolved;
}

typedef struct BindScratch {
    NodeMap constraints;
    NodeMap nodal;
    FemInts nodes;
    FemNodalLoads applied;
    CadDoubles n, dn, dn_xyz;
    CadVec3s corner;
    FemQuadraturePoints rule;
    Str why;
    Str trouble;
} BindScratch;

static void bind_scratch_free(BindScratch *s) {
    node_map_free(&s->constraints);
    node_map_free(&s->nodal);
    array_free(&s->nodes);
    array_free(&s->applied);
    array_free(&s->n);
    array_free(&s->dn);
    array_free(&s->dn_xyz);
    array_free(&s->corner);
    array_free(&s->rule);
    str_free(&s->why);
    str_free(&s->trouble);
}

bool fem_bind_study(const CadModel *model, const FemVolumeMesh *mesh, const FemStudy *study,
                    const FemBindOptions *options, FemAnalysisModel *out, FemBindReport *report) {
    fem_analysis_model_free(out);
    fem_bind_report_free(report);
    if (study->materials.len == 0) {
        str_set(&report->error, sv_from_cstr("a study needs at least one material"));
        return false;
    }
    if (mesh->nodes.len == 0 || (mesh->tets.len == 0 && mesh->hexes.len == 0)) {
        str_set(&report->error, sv_from_cstr("the mesh has no elements to analyse"));
        return false;
    }
    array_reserve(&out->nodes, mesh->nodes.len + 1);
    memcpy(out->nodes.items, mesh->nodes.items, mesh->nodes.len * sizeof(CadVec3));
    out->nodes.len = mesh->nodes.len;
    array_reserve(&out->materials, study->materials.len + 1);
    for (size_t i = 0; i < study->materials.len; ++i) {
        FemStudyMaterial copy;
        memset(&copy, 0, sizeof copy);
        fem_study_material_copy(&copy, &study->materials.items[i]);
        array_push(&out->materials, copy);
    }
    out->temperature = study->temperature;
    for (size_t i = 0; i < study->materials.len; ++i) {
        double ignored[6][6];
        Str why = STR_INIT;
        if (fem_study_material_constitutive_matrix(&study->materials.items[i], study->temperature, ignored, &why)) {
            str_free(&why);
            continue;
        }
        str_free(&report->error);
        report->error = why;
        return false;
    }

    // Elements, with their material from the section that covers their
    // body. There is no per-element body tag in a FemVolumeMesh yet, so a
    // single section applies to everything and several is reported rather
    // than guessed at -- which is honest about where the gap is instead of
    // silently using the first.
    int material = 0;
    if (study->sections.len != 0) {
        material = imax(0, imin((int)study->materials.len - 1, study->sections.items[0].material));
        if (study->sections.len > 1) {
            Str warning = STR_INIT;
            str_appendf(&warning,
                        "this study has %zu sections, and a volume mesh does not yet record which body each "
                        "element came from, so the first section's material was used for all of them",
                        study->sections.len);
            strlist_push(&report->warnings, str_view(&warning));
            str_free(&warning);
        }
    }
    if (mesh->tets.len != 0) {
        const FemElementShape shape = shape_of_tet(mesh);
        for (size_t i = 0; i < mesh->tets.len; ++i) {
            FemBoundElement element;
            element.shape = shape;
            element.material = material;
            element.nodes = (FemInts){NULL, 0, 0};
            if (shape == FEM_SHAPE_TET10) {
                for (int k = 0; k < 10; ++k) array_push(&element.nodes, mesh->tets10.items[i].n[k]);
            } else {
                array_push(&element.nodes, mesh->tets.items[i].a);
                array_push(&element.nodes, mesh->tets.items[i].b);
                array_push(&element.nodes, mesh->tets.items[i].c);
                array_push(&element.nodes, mesh->tets.items[i].d);
            }
            array_push(&out->elements, element);
        }
    }
    for (size_t i = 0; i < mesh->hexes.len; ++i) {
        FemBoundElement element;
        element.shape = FEM_SHAPE_HEX8;
        element.material = material;
        element.nodes = (FemInts){NULL, 0, 0};
        for (int k = 0; k < 8; ++k) array_push(&element.nodes, mesh->hexes.items[i].n[k]);
        array_push(&out->elements, element);
    }

    BindScratch s;
    memset(&s, 0, sizeof s);
    node_map_init(&s.constraints, sizeof(FemConstraint), dense_limit_for(mesh));
    node_map_init(&s.nodal, sizeof(CadVec3), dense_limit_for(mesh));
    bool ok = false;

    // Supports. A node named by two supports gets both, axis by axis,
    // which is what a person means by fixing one face in x and another
    // in y where they meet along an edge.
    for (size_t i = 0; i < study->supports.len; ++i) {
        const FemSupport *support = &study->supports.items[i];
        FemBoundCondition condition = condition_new(&support->label);
        if (!resolve(model, &support->where, options, &condition, report)) {
            array_push(&report->conditions, condition);
            continue;
        }
        if (support->where.kind == FEM_TARGET_FACE) fem_nodes_on_face(mesh, condition.entity, &s.nodes);
        else fem_nodes_on_edge(mesh, condition.entity, &s.nodes);
        condition.nodes = (int)s.nodes.len;
        for (size_t k = 0; k < s.nodes.len; ++k) {
            const int node = s.nodes.items[k];
            bool inserted = false;
            FemConstraint *at = node_map_at(&s.constraints, node, &inserted);
            at->node = node;
            for (int axis = 0; axis < 3; ++axis) {
                if (!support->fixed[axis]) continue;
                at->fixed[axis] = true;
                at->value[axis] = support->value[axis];
            }
        }
        if (s.nodes.len == 0) {
            Str warning = str_from_cstr("the support '");
            str_append(&warning, str_view(&support->label));
            str_append_cstr(&warning, "' resolved to a face the mesh has no nodes on");
            strlist_push(&report->warnings, str_view(&warning));
            str_free(&warning);
        }
        array_push(&report->conditions, condition);
    }
    node_map_each(&s.constraints, push_constraint, &out->constraints);

    // Loads.
    for (size_t i = 0; i < study->loads.len; ++i) {
        const FemLoad *load = &study->loads.items[i];
        FemBoundCondition condition = condition_new(&load->label);
        if (load->kind == FEM_LOAD_GRAVITY) {
            condition.status = CAD_RESOLVED;
            // Density times acceleration, integrated over each element --
            // which for a graded mesh is not the same as the total weight
            // split between the nodes, and is what puts the weight of a
            // fine region in the fine region.
            for (size_t e = 0; e < out->elements.len; ++e) {
                const FemBoundElement *element = &out->elements.items[e];
                if (!fem_quadrature(element->shape, 0, &s.rule, &s.why)) {
                    str_set(&report->error, str_view(&s.why));
                    str_free(&condition.label);
                    str_free(&condition.explanation);
                    goto done;
                }
                array_clear(&s.corner);
                for (size_t k = 0; k < element->nodes.len; ++k) {
                    array_push(&s.corner, out->nodes.items[element->nodes.items[k]]);
                }
                const double density = out->materials.items[element->material].density;
                for (size_t q = 0; q < s.rule.len; ++q) {
                    const FemQuadraturePoint *point = &s.rule.items[q];
                    fem_shape_functions(element->shape, point->at, &s.n, &s.dn);
                    const double determinant =
                        fem_element_jacobian(element->shape, s.corner.items, s.dn.items, &s.dn_xyz);
                    const double scale = determinant * point->weight * density;
                    for (size_t a = 0; a < element->nodes.len; ++a) {
                        const CadVec3 share = cad_v3_scale(load->vector, s.n.items[a] * scale);
                        add_vec(&s.nodal, element->nodes.items[a], share);
                        condition.force = cad_v3_add(condition.force, share);
                    }
                }
            }
            ++report->resolved;
            array_push(&report->conditions, condition);
            continue;
        }
        if (!resolve(model, &load->where, options, &condition, report)) {
            array_push(&report->conditions, condition);
            continue;
        }
        double area = 0.0;
        if (load->where.kind != FEM_TARGET_FACE) {
            str_set(&report->error, sv_from_cstr("a "));
            str_append(&report->error, str_view(&load->label));
            str_append_cstr(&report->error,
                            " on an edge is a line load, which wants a one-dimensional element to "
                            "integrate over and is not written yet");
            str_free(&condition.label);
            str_free(&condition.explanation);
            goto done;
        }
        CadVec3 traction = {0.0, 0.0, 0.0};
        double pressure = 0.0;
        if (load->kind == FEM_LOAD_PRESSURE) {
            pressure = load->magnitude;
        } else if (load->kind == FEM_LOAD_TRACTION) {
            traction = load->vector;
        }
        if (!fem_face_traction(mesh, condition.entity, traction, pressure, &s.applied, &area, &s.why)) {
            str_set(&report->error, str_view(&s.why));
            str_free(&condition.label);
            str_free(&condition.explanation);
            goto done;
        }
        if (load->kind == FEM_LOAD_FORCE) {
            // A TOTAL FORCE IS A TRACTION OF ITSELF OVER THE AREA. Working
            // it out that way rather than splitting it between the nodes
            // is what makes it right on a graded mesh, and on a
            // second-order one it is the difference between right and
            // visibly wrong: the consistent share of a quadratic
            // triangle's corner node is negative, and nothing about
            // dividing equally can produce that.
            if (!(area > 0.0)) {
                str_set(&report->error, sv_from_cstr("the face '"));
                str_append(&report->error, str_view(&load->label));
                str_append_cstr(&report->error, "' names has no area");
                str_free(&condition.label);
                str_free(&condition.explanation);
                goto done;
            }
            if (!fem_face_traction(mesh, condition.entity, cad_v3_scale(load->vector, 1.0 / area), 0.0, &s.applied,
                                   &area, &s.why)) {
                str_set(&report->error, str_view(&s.why));
                str_free(&condition.label);
                str_free(&condition.explanation);
                goto done;
            }
        }
        condition.area = area;
        for (size_t k = 0; k < s.applied.len; ++k) {
            add_vec(&s.nodal, s.applied.items[k].node, s.applied.items[k].force);
            condition.force = cad_v3_add(condition.force, s.applied.items[k].force);
        }
        condition.nodes = (int)s.applied.len;
        array_push(&report->conditions, condition);
    }
    node_map_each(&s.nodal, push_load, &out->loads);

    if (report->ambiguous != 0 || report->lost != 0) {
        for (size_t i = 0; i < report->conditions.len; ++i) {
            const FemBoundCondition *condition = &report->conditions.items[i];
            if (condition->status == CAD_RESOLVED) continue;
            if (s.trouble.len != 0) str_append_cstr(&s.trouble, "; ");
            str_append_cstr(&s.trouble, "'");
            str_append(&s.trouble, str_view(&condition->label));
            str_append_cstr(&s.trouble, "' is ");
            str_append_cstr(&s.trouble, condition->status == CAD_AMBIGUOUS ? "ambiguous" : "lost");
            str_append_cstr(&s.trouble, " (");
            str_append(&s.trouble, str_view(&condition->explanation));
            str_append_cstr(&s.trouble, ")");
        }
        if (!options->allow_unresolved) {
            str_set(&report->error, sv_from_cstr("this study refers to geometry that cannot be found in the model: "));
            str_append(&report->error, str_view(&s.trouble));
            goto done;
        }
        Str warning = str_from_cstr("bound with unresolved conditions: ");
        str_append(&warning, str_view(&s.trouble));
        strlist_push(&report->warnings, str_view(&warning));
        str_free(&warning);
    }
    if (out->constraints.len == 0) {
        str_set(&report->error, sv_from_cstr("nothing in this study holds the model still, so it has no unique solution"));
        goto done;
    }
    report->ok = true;
    ok = true;

done:
    bind_scratch_free(&s);
    return ok;
}
