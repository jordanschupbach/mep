#include "fem_model.h"

#include "json.h"

#include <stdlib.h>

#include "base/array.h"

static int imax(int a, int b) { return (a < b) ? b : a; }

// The eight corners of the isoparametric reference hexahedron, in the
// node order FemElement documents. Shared with fem_solve.c's shape
// functions through that documented convention rather than a header
// constant, since the two need it in different forms.
static const double kHexCorner[8][3] = {{-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1},
                                        {-1, -1, 1},  {1, -1, 1},  {1, 1, 1},  {-1, 1, 1}};

// Jacobian determinant of a Hex8 at one reference point -- duplicated
// here (fem_solve.c has the full shape-function machinery) because
// validation must be usable without pulling in the solver, and because
// this only needs the determinant, not the inverse or the B matrix.
static double hex_jacobian_determinant(const FemModel *model, const FemElement *element, double xi, double eta,
                                       double zeta) {
    // dN/dxi, dN/deta, dN/dzeta for the trilinear shape functions.
    double jacobian[3][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
    for (int n = 0; n < 8; ++n) {
        const double sx = kHexCorner[n][0];
        const double sy = kHexCorner[n][1];
        const double sz = kHexCorner[n][2];
        const double dn[3] = {0.125 * sx * (1.0 + sy * eta) * (1.0 + sz * zeta),
                              0.125 * (1.0 + sx * xi) * sy * (1.0 + sz * zeta),
                              0.125 * (1.0 + sx * xi) * (1.0 + sy * eta) * sz};
        const CadVec3 *p = &model->nodes.items[element->nodes[n]];
        for (int r = 0; r < 3; ++r) {
            jacobian[r][0] += dn[r] * p->x;
            jacobian[r][1] += dn[r] * p->y;
            jacobian[r][2] += dn[r] * p->z;
        }
    }
    return jacobian[0][0] * (jacobian[1][1] * jacobian[2][2] - jacobian[1][2] * jacobian[2][1]) -
           jacobian[0][1] * (jacobian[1][0] * jacobian[2][2] - jacobian[1][2] * jacobian[2][0]) +
           jacobian[0][2] * (jacobian[1][0] * jacobian[2][1] - jacobian[1][1] * jacobian[2][0]);
}

void fem_material_init(FemMaterial *m) {
    m->name = str_from_cstr("default");
    m->youngs_modulus = 210e9;
    m->poissons_ratio = 0.3;
    m->density = 7850.0;
}

void fem_material_free(FemMaterial *m) { str_free(&m->name); }

bool fem_material_is_valid(const FemMaterial *m, Str *error) {
    if (!(m->youngs_modulus > 0.0)) {
        str_clear(error);
        str_appendf(error, "Young's modulus must be positive (got %f)", m->youngs_modulus);
        return false;
    }
    if (!(m->poissons_ratio > -1.0 && m->poissons_ratio < 0.5)) {
        str_clear(error);
        str_appendf(error,
                    "Poisson's ratio must lie in (-1, 0.5), exclusive (got %f); 0.5 exactly is incompressible and "
                    "needs a mixed formulation this solver does not have",
                    m->poissons_ratio);
        return false;
    }
    if (!(m->density >= 0.0)) {
        str_set(error, sv_from_cstr("density must not be negative"));
        return false;
    }
    return true;
}

void fem_model_init(FemModel *m) {
    m->nodes = (CadVec3s){NULL, 0, 0};
    m->elements = (FemElements){NULL, 0, 0};
    fem_material_init(&m->material);
    m->constraints = (FemConstraints){NULL, 0, 0};
    m->loads = (FemNodalLoads){NULL, 0, 0};
}

void fem_model_free(FemModel *m) {
    array_free(&m->nodes);
    array_free(&m->elements);
    fem_material_free(&m->material);
    array_free(&m->constraints);
    array_free(&m->loads);
}

int fem_model_node_count(const FemModel *m) { return (int)m->nodes.len; }
int fem_model_element_count(const FemModel *m) { return (int)m->elements.len; }
int fem_model_dof_count(const FemModel *m) { return fem_model_node_count(m) * 3; }

bool fem_model_validate(const FemModel *m, Str *error) {
    if (m->nodes.len == 0) {
        str_set(error, sv_from_cstr("model has no nodes"));
        return false;
    }
    if (m->elements.len == 0) {
        str_set(error, sv_from_cstr("model has no elements"));
        return false;
    }
    if (!fem_material_is_valid(&m->material, error)) return false;

    const int node_count = fem_model_node_count(m);
    for (size_t e = 0; e < m->elements.len; ++e) {
        for (int n = 0; n < 8; ++n) {
            const int index = m->elements.items[e].nodes[n];
            if (index < 0 || index >= node_count) {
                str_clear(error);
                str_appendf(error, "element %zu references node %d, which does not exist", e, index);
                return false;
            }
        }
        // Check the Jacobian at all eight corners, not just the centre: a
        // badly-shaped hex can be positive at the centre and inverted in a
        // corner, and an element that is inverted anywhere contributes a
        // wrong (and possibly negative-definite) stiffness.
        for (int c = 0; c < 8; ++c) {
            const double det = hex_jacobian_determinant(m, &m->elements.items[e], kHexCorner[c][0], kHexCorner[c][1],
                                                        kHexCorner[c][2]);
            if (det <= 0.0) {
                str_clear(error);
                str_appendf(error,
                            "element %zu has a non-positive Jacobian (%f) at corner %d; it is inverted or degenerate, "
                            "most often from nodes listed in the wrong order",
                            e, det, c);
                return false;
            }
        }
    }

    for (size_t i = 0; i < m->constraints.len; ++i) {
        const FemConstraint *c = &m->constraints.items[i];
        if (c->node < 0 || c->node >= node_count) {
            str_clear(error);
            str_appendf(error, "constraint references node %d, which does not exist", c->node);
            return false;
        }
    }
    for (size_t i = 0; i < m->loads.len; ++i) {
        const FemNodalLoad *l = &m->loads.items[i];
        if (l->node < 0 || l->node >= node_count) {
            str_clear(error);
            str_appendf(error, "load references node %d, which does not exist", l->node);
            return false;
        }
    }

    // Six rigid-body modes have to be removed for a static solve to have
    // a unique answer. Counting fixed axes is a necessary condition, not
    // a sufficient one (six constraints all on one node still leave the
    // body free to rotate about it), so the factorization's own
    // zero-pivot detection remains the real check -- this one exists to
    // turn the most common mistake into a clear message instead.
    int fixed_axes = 0;
    for (size_t i = 0; i < m->constraints.len; ++i) {
        for (int a = 0; a < 3; ++a) {
            if (m->constraints.items[i].fixed[a]) ++fixed_axes;
        }
    }
    if (fixed_axes < 6) {
        str_clear(error);
        str_appendf(error,
                    "model has only %d fixed degrees of freedom; at least 6 are needed to remove the rigid-body "
                    "modes, or the stiffness matrix is singular",
                    fixed_axes);
        return false;
    }
    return true;
}

CadBox3 fem_model_bounding_box(const FemModel *m) {
    CadBox3 box = cad_box3_empty();
    for (size_t i = 0; i < m->nodes.len; ++i) cad_box3_expand(&box, m->nodes.items[i]);
    return box;
}

void fem_make_box_mesh(CadVec3 min_corner, CadVec3 size, const int divisions[3], const FemMaterial *material,
                       FemModel *out) {
    FemModel model;
    fem_model_init(&model);
    str_set(&model.material.name, str_view(&material->name));
    model.material.youngs_modulus = material->youngs_modulus;
    model.material.poissons_ratio = material->poissons_ratio;
    model.material.density = material->density;
    const int nx = imax(1, divisions[0]);
    const int ny = imax(1, divisions[1]);
    const int nz = imax(1, divisions[2]);

    array_reserve(&model.nodes, (size_t)((nx + 1) * (ny + 1) * (nz + 1)));
    for (int k = 0; k <= nz; ++k) {
        for (int j = 0; j <= ny; ++j) {
            for (int i = 0; i <= nx; ++i) {
                array_push(&model.nodes, cad_v3(min_corner.x + size.x * (double)i / (double)nx,
                                                min_corner.y + size.y * (double)j / (double)ny,
                                                min_corner.z + size.z * (double)k / (double)nz));
            }
        }
    }

#define NODE_AT(i, j, k) ((i) + (nx + 1) * ((j) + (ny + 1) * (k)))
    array_reserve(&model.elements, (size_t)(nx * ny * nz));
    for (int k = 0; k < nz; ++k) {
        for (int j = 0; j < ny; ++j) {
            for (int i = 0; i < nx; ++i) {
                FemElement e;
                e.type = FEM_ELEMENT_HEX8;
                // The isoparametric order FemElement documents: the -zeta
                // face first, counter-clockwise seen from +zeta, then the
                // +zeta face in the same rotational order. Getting this
                // wrong inverts the element, which validation catches.
                e.nodes[0] = NODE_AT(i, j, k);
                e.nodes[1] = NODE_AT(i + 1, j, k);
                e.nodes[2] = NODE_AT(i + 1, j + 1, k);
                e.nodes[3] = NODE_AT(i, j + 1, k);
                e.nodes[4] = NODE_AT(i, j, k + 1);
                e.nodes[5] = NODE_AT(i + 1, j, k + 1);
                e.nodes[6] = NODE_AT(i + 1, j + 1, k + 1);
                e.nodes[7] = NODE_AT(i, j + 1, k + 1);
                array_push(&model.elements, e);
            }
        }
    }
#undef NODE_AT
    fem_model_free(out);
    *out = model;
}

void fem_box_mesh_face_nodes(const int divisions[3], int axis, bool max_side, FemInts *out) {
    if (axis < 0 || axis > 2) return;
    const int nx = imax(1, divisions[0]);
    const int ny = imax(1, divisions[1]);
    const int nz = imax(1, divisions[2]);
    const int counts[3] = {nx, ny, nz};
    const int target = max_side ? counts[axis] : 0;
    for (int k = 0; k <= nz; ++k) {
        for (int j = 0; j <= ny; ++j) {
            for (int i = 0; i <= nx; ++i) {
                const int coordinate[3] = {i, j, k};
                if (coordinate[axis] != target) continue;
                array_push(out, i + (nx + 1) * (j + (ny + 1) * k));
            }
        }
    }
}

// ---------------------------------------------------------------------
// JSON
// ---------------------------------------------------------------------

static void push_number(JsonValue *arr, double x) { json_set_number(json_array_push(arr), x); }

// Moves `*value` in as `key`, so a member left untouched stays JSON null
// exactly as an empty array the C++ encoder never pushed to did.
static void set_member(JsonValue *obj, const char *key, JsonValue *value) {
    JsonValue *slot = json_object_set(obj, sv_from_cstr(key));
    *slot = *value;
    json_init(value);
}

void fem_model_to_json(const FemModel *m, Str *out) {
    JsonValue root;
    json_init(&root);
    json_set_object(&root);
    // Flat coordinate and connectivity arrays rather than an array of
    // objects: for a mesh of any size the difference in both encode time
    // and message size is large, and neither end ever reads this by
    // random access.
    JsonValue nodes;
    json_init(&nodes);
    for (size_t i = 0; i < m->nodes.len; ++i) {
        const CadVec3 p = m->nodes.items[i];
        push_number(&nodes, p.x);
        push_number(&nodes, p.y);
        push_number(&nodes, p.z);
    }
    set_member(&root, "nodes", &nodes);

    JsonValue elements;
    json_init(&elements);
    for (size_t i = 0; i < m->elements.len; ++i) {
        for (int n = 0; n < 8; ++n) push_number(&elements, (double)m->elements.items[i].nodes[n]);
    }
    set_member(&root, "hexes", &elements);

    JsonValue material;
    json_init(&material);
    json_set_string(json_object_set(&material, sv_from_cstr("name")), str_view(&m->material.name));
    json_set_number(json_object_set(&material, sv_from_cstr("youngs_modulus")), m->material.youngs_modulus);
    json_set_number(json_object_set(&material, sv_from_cstr("poissons_ratio")), m->material.poissons_ratio);
    json_set_number(json_object_set(&material, sv_from_cstr("density")), m->material.density);
    set_member(&root, "material", &material);

    JsonValue constraints;
    json_init(&constraints);
    for (size_t i = 0; i < m->constraints.len; ++i) {
        const FemConstraint *c = &m->constraints.items[i];
        JsonValue *item = json_array_push(&constraints);
        json_set_number(json_object_set(item, sv_from_cstr("node")), (double)c->node);
        // One member at a time: adding a member may move the others.
        JsonValue *fixed = json_object_set(item, sv_from_cstr("fixed"));
        json_set_array(fixed);
        for (int a = 0; a < 3; ++a) json_set_bool(json_array_push(fixed), c->fixed[a]);
        JsonValue *value = json_object_set(item, sv_from_cstr("value"));
        json_set_array(value);
        for (int a = 0; a < 3; ++a) push_number(value, c->value[a]);
    }
    set_member(&root, "constraints", &constraints);

    JsonValue loads;
    json_init(&loads);
    for (size_t i = 0; i < m->loads.len; ++i) {
        const FemNodalLoad *l = &m->loads.items[i];
        JsonValue *item = json_array_push(&loads);
        json_set_number(json_object_set(item, sv_from_cstr("node")), (double)l->node);
        JsonValue *force = json_object_set(item, sv_from_cstr("force"));
        json_set_array(force);
        push_number(force, l->force.x);
        push_number(force, l->force.y);
        push_number(force, l->force.z);
    }
    set_member(&root, "loads", &loads);
    json_dump(out, &root);
    json_free(&root);
}

// The C++ Json accessors' semantics, over a possibly-NULL member: a
// missing member reads as null, and a value of the wrong type reads as the
// fallback.
static const JsonValue *member(const JsonValue *obj, const char *key) {
    return obj ? json_object_get(obj, sv_from_cstr(key)) : NULL;
}
static double as_double(const JsonValue *v, double fallback) {
    return (v && v->type == JSON_NUMBER) ? v->number : fallback;
}
static int as_int(const JsonValue *v, int fallback) { return (v && v->type == JSON_NUMBER) ? (int)v->number : fallback; }
static bool as_bool(const JsonValue *v) { return (v && v->type == JSON_BOOL) ? v->boolean : false; }
static size_t items_len(const JsonValue *v) { return (v && v->type == JSON_ARRAY) ? v->len : 0; }

bool fem_model_from_json(StrView text, FemModel *out, Str *error) {
    JsonValue root;
    json_init(&root);
    if (!json_parse(text, &root)) {
        str_set(error, sv_from_cstr("model is not valid JSON"));
        return false;
    }
    FemModel model;
    fem_model_init(&model);
    bool ok = false;

    const JsonValue *nodes = member(&root, "nodes");
    if (!(nodes && nodes->type == JSON_ARRAY) || nodes->len % 3 != 0) {
        str_set(error, sv_from_cstr("\"nodes\" must be an array of x,y,z triples"));
        goto done;
    }
    array_reserve(&model.nodes, nodes->len / 3);
    for (size_t i = 0; i + 2 < nodes->len; i += 3) {
        array_push(&model.nodes, cad_v3(as_double(&nodes->items[i], 0.0), as_double(&nodes->items[i + 1], 0.0),
                                        as_double(&nodes->items[i + 2], 0.0)));
    }

    const JsonValue *hexes = member(&root, "hexes");
    if (!(hexes && hexes->type == JSON_ARRAY) || hexes->len % 8 != 0) {
        str_set(error, sv_from_cstr("\"hexes\" must be an array of 8-node connectivity records"));
        goto done;
    }
    array_reserve(&model.elements, hexes->len / 8);
    for (size_t i = 0; i + 7 < hexes->len; i += 8) {
        FemElement e;
        e.type = FEM_ELEMENT_HEX8;
        for (int n = 0; n < 8; ++n) e.nodes[n] = as_int(&hexes->items[i + (size_t)n], 0);
        array_push(&model.elements, e);
    }

    const JsonValue *material = member(&root, "material");
    const JsonValue *name = member(material, "name");
    str_set(&model.material.name, (name && name->type == JSON_STRING) ? str_view(&name->string) : sv_from_cstr("default"));
    // Defaults rather than errors for a missing material: a request that
    // omits it means "use structural steel", which is far more often what
    // was intended than a typo worth rejecting the whole solve over.
    model.material.youngs_modulus = as_double(member(material, "youngs_modulus"), 210e9);
    model.material.poissons_ratio = as_double(member(material, "poissons_ratio"), 0.3);
    model.material.density = as_double(member(material, "density"), 7850.0);

    const JsonValue *constraints = member(&root, "constraints");
    if (constraints && constraints->type == JSON_ARRAY) {
        for (size_t k = 0; k < constraints->len; ++k) {
            const JsonValue *item = &constraints->items[k];
            FemConstraint c = {0, {false, false, false}, {0.0, 0.0, 0.0}};
            c.node = as_int(member(item, "node"), -1);
            const JsonValue *fixed = member(item, "fixed");
            const JsonValue *value = member(item, "value");
            for (int a = 0; a < 3; ++a) {
                const size_t ai = (size_t)a;
                if (ai < items_len(fixed)) c.fixed[a] = as_bool(&fixed->items[ai]);
                if (ai < items_len(value)) c.value[a] = as_double(&value->items[ai], 0.0);
            }
            array_push(&model.constraints, c);
        }
    }

    const JsonValue *loads = member(&root, "loads");
    if (loads && loads->type == JSON_ARRAY) {
        for (size_t k = 0; k < loads->len; ++k) {
            const JsonValue *item = &loads->items[k];
            FemNodalLoad l = {0, {0.0, 0.0, 0.0}};
            l.node = as_int(member(item, "node"), -1);
            const JsonValue *force = member(item, "force");
            if (items_len(force) >= 3) {
                l.force = cad_v3(as_double(&force->items[0], 0.0), as_double(&force->items[1], 0.0),
                                 as_double(&force->items[2], 0.0));
            }
            array_push(&model.loads, l);
        }
    }
    ok = true;

done:
    json_free(&root);
    if (ok) {
        fem_model_free(out);
        *out = model;
    } else {
        fem_model_free(&model);
    }
    return ok;
}
