#include "fem_assemble.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/sort.h"

static double dmax(double a, double b) { return (a < b) ? b : a; }

void fem_mpc_init(FemMultiPointConstraint *c) {
    c->label = str_from_cstr("constraint");
    c->terms = (FemConstraintTerms){NULL, 0, 0};
    c->value = 0.0;
}

void fem_mpc_free(FemMultiPointConstraint *c) {
    str_free(&c->label);
    array_free(&c->terms);
}

void fem_mpcs_free(FemMultiPointConstraints *c) {
    for (size_t i = 0; i < c->len; ++i) fem_mpc_free(&c->items[i]);
    array_free(c);
}

bool fem_expand_rigid_link(const FemAnalysisModel *model, const FemRigidLink *link, FemMultiPointConstraints *out,
                           Str *error) {
    const int node_count = fem_analysis_model_node_count(model);
    if (link->controlling < 0 || link->controlling >= node_count) {
        str_set(error, sv_from_cstr("the rigid link '"));
        str_append(error, str_view(&link->label));
        str_append_cstr(error, "' has no controlling node");
        return false;
    }
    for (size_t i = 0; i < link->dependent.len; ++i) {
        const int node = link->dependent.items[i];
        if (node < 0 || node >= node_count) {
            str_set(error, sv_from_cstr("the rigid link '"));
            str_append(error, str_view(&link->label));
            str_append_cstr(error, "' names a node that does not exist");
            return false;
        }
        if (node == link->controlling) continue;
        for (int axis = 0; axis < 3; ++axis) {
            FemMultiPointConstraint row;
            row.label = str_from(str_view(&link->label));
            row.terms = (FemConstraintTerms){NULL, 0, 0};
            const FemConstraintTerm a = {node, axis, 1.0};
            const FemConstraintTerm b = {link->controlling, axis, -1.0};
            array_push(&row.terms, a);
            array_push(&row.terms, b);
            row.value = 0.0;
            array_push(out, row);
        }
    }
    return true;
}

void fem_sparsity_pattern_free(FemSparsityPattern *p) {
    array_free(&p->row_start);
    array_free(&p->col_index);
    p->dofs = 0;
}

int fem_sparsity_pattern_non_zeros(const FemSparsityPattern *p) { return (int)p->col_index.len; }

static int cmp_int(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

bool fem_sparsity_pattern_build(FemSparsityPattern *p, const FemAnalysisModel *model, Str *error) {
    array_clear(&p->row_start);
    array_clear(&p->col_index);
    const int node_count = fem_analysis_model_node_count(model);
    p->dofs = node_count * 3;
    if (p->dofs == 0) {
        str_set(error, sv_from_cstr("the model has no nodes"));
        return false;
    }
    // Each row's columns, each once and in order. Two degrees of freedom
    // share an entry exactly when some element holds both their nodes, so
    // the pattern is the node adjacency with every node widened to its
    // three axes: gathered here as each node's neighbours (from every
    // element it is in, itself included), sorted and made unique.
    const size_t nodes = (size_t)node_count;
    size_t *count = calloc(nodes + 1, sizeof *count);
    for (size_t e = 0; e < model->elements.len; ++e) {
        const FemBoundElement *element = &model->elements.items[e];
        for (size_t k = 0; k < element->nodes.len; ++k) {
            const int node = element->nodes.items[k];
            if (node >= 0 && node < node_count) continue;
            str_clear(error);
            str_appendf(error, "an element refers to node %d, which does not exist", node);
            free(count);
            return false;
        }
        for (size_t k = 0; k < element->nodes.len; ++k) count[element->nodes.items[k]] += element->nodes.len;
    }
    size_t *start = malloc((nodes + 1) * sizeof *start);
    start[0] = 0;
    for (size_t i = 0; i < nodes; ++i) start[i + 1] = start[i] + count[i];
    int *neighbours = malloc((start[nodes] + 1) * sizeof *neighbours);
    for (size_t i = 0; i < nodes; ++i) count[i] = 0;
    for (size_t e = 0; e < model->elements.len; ++e) {
        const FemBoundElement *element = &model->elements.items[e];
        for (size_t a = 0; a < element->nodes.len; ++a) {
            const size_t node = (size_t)element->nodes.items[a];
            for (size_t b = 0; b < element->nodes.len; ++b) {
                neighbours[start[node] + count[node]++] = element->nodes.items[b];
            }
        }
    }
    // A node no element uses would give an empty row and a singular
    // matrix; the diagonal is added so the structure is at least square
    // and the failure is the solver's to report rather than the
    // pattern's to hide.
    array_push(&p->row_start, 0);
    for (size_t node = 0; node < nodes; ++node) {
        int *list = neighbours + start[node];
        size_t len = count[node];
        sort_stable(list, len, sizeof(int), cmp_int, NULL);
        size_t kept = 0;
        for (size_t i = 0; i < len; ++i) {
            if (kept > 0 && list[kept - 1] == list[i]) continue;
            list[kept++] = list[i];
        }
        len = kept;
        for (int i = 0; i < 3; ++i) {
            const int row = (int)node * 3 + i;
            bool diagonal_done = false;
            for (size_t k = 0; k < len; ++k) {
                for (int j = 0; j < 3; ++j) {
                    const int column = list[k] * 3 + j;
                    if (!diagonal_done && row < column) {
                        array_push(&p->col_index, row);
                        diagonal_done = true;
                    }
                    if (column == row) diagonal_done = true;
                    array_push(&p->col_index, column);
                }
            }
            if (!diagonal_done) array_push(&p->col_index, row);
            array_push(&p->row_start, (int)p->col_index.len);
        }
    }
    free(count);
    free(start);
    free(neighbours);
    return true;
}

int fem_sparsity_pattern_find(const FemSparsityPattern *p, int row, int col) {
    if (row < 0 || row >= p->dofs) return -1;
    size_t lo = (size_t)p->row_start.items[row];
    const size_t end = (size_t)p->row_start.items[row + 1];
    size_t hi = end;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (p->col_index.items[mid] < col) lo = mid + 1;
        else hi = mid;
    }
    if (lo == end || p->col_index.items[lo] != col) return -1;
    return (int)lo;
}

bool fem_assemble_stiffness_pattern(const FemAnalysisModel *model, const FemSparsityPattern *pattern, NumCsr *out,
                                    Str *error) {
    str_clear(error);
    if (pattern->dofs != fem_analysis_model_node_count(model) * 3) {
        str_set(error, sv_from_cstr("the sparsity pattern was built for a different model"));
        return false;
    }
    const size_t nnz = (size_t)fem_sparsity_pattern_non_zeros(pattern);
    double *values = calloc(nnz + 1, sizeof *values);

    // ONE CONSTITUTIVE MATRIX PER MATERIAL WHEN THE MODEL IS ISOTHERMAL,
    // AND ONE PER ELEMENT WHEN IT IS NOT. Building it costs a matrix
    // inversion for an orthotropic material, so it is worth not doing per
    // element -- but a model carrying a temperature field has a different
    // modulus in every element, and using one average would throw away
    // exactly the variation a thermal-stress problem is about.
    const bool isothermal = model->node_temperature.len == 0;
    double(*constitutive)[6][6] = calloc(model->materials.len + 1, sizeof *constitutive);
    CadVec3s corner = {NULL, 0, 0};
    CadDoubles k = {NULL, 0, 0};
    FemInts dof = {NULL, 0, 0};
    bool ok = false;
    if (isothermal) {
        for (size_t i = 0; i < model->materials.len; ++i) {
            if (!fem_study_material_constitutive_matrix(&model->materials.items[i], model->temperature,
                                                        constitutive[i], error)) {
                goto done;
            }
        }
    }

    for (size_t e = 0; e < model->elements.len; ++e) {
        const FemBoundElement *element = &model->elements.items[e];
        if (element->material < 0 || element->material >= (int)model->materials.len) {
            str_clear(error);
            str_appendf(error, "an element names material %d, which the model does not have", element->material);
            goto done;
        }
        double d[6][6];
        if (isothermal) {
            memcpy(d, constitutive[element->material], sizeof d);
        } else if (!fem_study_material_constitutive_matrix(
                       &model->materials.items[element->material],
                       fem_analysis_model_mean_temperature(model, element->nodes.items, element->nodes.len), d,
                       error)) {
            goto done;
        }
        array_clear(&corner);
        for (size_t i = 0; i < element->nodes.len; ++i) array_push(&corner, model->nodes.items[element->nodes.items[i]]);
        const FemElementOptions options = FEM_ELEMENT_OPTIONS_INIT;
        if (!fem_element_stiffness_with(element->shape, corner.items, corner.len, (const double(*)[6])d, &options,
                                        &k, error)) {
            goto done;
        }
        const int size = (int)element->nodes.len * 3;
        array_clear(&dof);
        for (size_t i = 0; i < element->nodes.len; ++i) {
            for (int axis = 0; axis < 3; ++axis) array_push(&dof, element->nodes.items[i] * 3 + axis);
        }
        for (int r = 0; r < size; ++r) {
            for (int c = 0; c < size; ++c) {
                const double value = k.items[r * size + c];
                if (value == 0.0) continue;
                const int at = fem_sparsity_pattern_find(pattern, dof.items[r], dof.items[c]);
                if (at < 0) {
                    str_set(error, sv_from_cstr("the sparsity pattern has no entry for a value the element "
                                                "stiffness produced, so the pattern and the connectivity disagree"));
                    goto done;
                }
                values[at] += value;
            }
        }
    }

    {
        NumTriplet *triplets = malloc((nnz + 1) * sizeof *triplets);
        size_t count = 0;
        for (int row = 0; row < pattern->dofs; ++row) {
            for (int at = pattern->row_start.items[row]; at < pattern->row_start.items[row + 1]; ++at) {
                triplets[count].row = row;
                triplets[count].col = pattern->col_index.items[at];
                triplets[count].value = values[at];
                ++count;
            }
        }
        num_csr_free(out);
        num_csr_from_triplets(pattern->dofs, pattern->dofs, triplets, count, out);
        free(triplets);
    }
    ok = true;

done:
    free(values);
    free(constitutive);
    array_free(&corner);
    array_free(&k);
    array_free(&dof);
    return ok;
}

void fem_assemble_loads(const FemAnalysisModel *model, CadDoubles *out) {
    const int node_count = fem_analysis_model_node_count(model);
    array_clear(out);
    array_resize(out, (size_t)(node_count * 3));
    for (size_t i = 0; i < model->loads.len; ++i) {
        const FemNodalLoad *load = &model->loads.items[i];
        if (load->node < 0 || load->node >= node_count) continue;
        out->items[load->node * 3 + 0] += load->force.x;
        out->items[load->node * 3 + 1] += load->force.y;
        out->items[load->node * 3 + 2] += load->force.z;
    }
}

void fem_system_free(FemSystem *s) {
    num_csr_free(&s->matrix);
    array_free(&s->rhs);
    array_free(&s->dof_of_row);
    array_free(&s->fixed);
    array_free(&s->prescribed);
    s->multipliers = 0;
}

int fem_system_size(const FemSystem *s) { return (int)s->rhs.len; }

void fem_system_expand(const FemSystem *s, const double *reduced, size_t reduced_len, CadDoubles *full) {
    array_clear(full);
    array_resize(full, s->fixed.len);
    for (size_t i = 0; i < s->fixed.len; ++i) {
        if (s->fixed.items[i]) full->items[i] = s->prescribed.items[i];
    }
    for (size_t row = 0; row < s->dof_of_row.len && row < reduced_len; ++row) {
        if (s->dof_of_row.items[row] < 0) continue;
        full->items[s->dof_of_row.items[row]] = reduced[row];
    }
}

typedef struct Triplets {
    NumTriplet *items;
    size_t len, cap;
} Triplets;

static void push_triplet(Triplets *t, int row, int col, double value) {
    const NumTriplet x = {row, col, value};
    array_push(t, x);
}

// One multi-point constraint as a row of C over the free degrees of
// freedom: terms[begin, end) of the flat term list.
typedef struct CRow {
    size_t begin, end;
} CRow;

typedef struct CRows {
    CRow *items;
    size_t len, cap;
} CRows;

typedef struct CTerm {
    int column;
    double coefficient;
} CTerm;

typedef struct CTerms {
    CTerm *items;
    size_t len, cap;
} CTerms;

bool fem_build_system(const FemAnalysisModel *model, const FemMultiPointConstraint *constraints, size_t count,
                      const FemAssemblyOptions *options, FemSystem *out, Str *error) {
    fem_system_free(out);
    FemSparsityPattern pattern = {0, {NULL, 0, 0}, {NULL, 0, 0}};
    NumCsr stiffness = NUM_CSR_INIT;
    CadDoubles load = {NULL, 0, 0};
    int *row_of_dof = NULL;
    double *rhs = NULL;
    Triplets triplets = {NULL, 0, 0};
    CRows c_rows = {NULL, 0, 0};
    CTerms c_terms = {NULL, 0, 0};
    CadDoubles c_values = {NULL, 0, 0};
    bool ok = false;

    if (!fem_sparsity_pattern_build(&pattern, model, error)) goto done;
    if (!fem_assemble_stiffness_pattern(model, &pattern, &stiffness, error)) goto done;
    fem_assemble_loads(model, &load);
    const int dofs = pattern.dofs;
    const int node_count = fem_analysis_model_node_count(model);

    array_resize(&out->fixed, (size_t)dofs);
    array_resize(&out->prescribed, (size_t)dofs);
    for (size_t i = 0; i < model->constraints.len; ++i) {
        const FemConstraint *constraint = &model->constraints.items[i];
        if (constraint->node < 0 || constraint->node >= node_count) {
            str_clear(error);
            str_appendf(error, "a constraint names node %d, which the model does not have", constraint->node);
            goto done;
        }
        for (int axis = 0; axis < 3; ++axis) {
            if (!constraint->fixed[axis]) continue;
            out->fixed.items[constraint->node * 3 + axis] = true;
            out->prescribed.items[constraint->node * 3 + axis] = constraint->value[axis];
        }
    }

    // ELIMINATION: the free degrees of freedom keep their equations, and
    // a prescribed one's column moves to the right-hand side as the force
    // it takes to hold it there.
    row_of_dof = malloc(((size_t)dofs + 1) * sizeof *row_of_dof);
    for (int i = 0; i < dofs; ++i) {
        row_of_dof[i] = -1;
        if (out->fixed.items[i]) continue;
        row_of_dof[i] = (int)out->dof_of_row.len;
        array_push(&out->dof_of_row, i);
    }
    const int free_count = (int)out->dof_of_row.len;
    if (free_count == 0) {
        str_set(error, sv_from_cstr("every degree of freedom is prescribed, so there is nothing to solve for"));
        goto done;
    }

    rhs = calloc((size_t)free_count + count + 1, sizeof *rhs);
    double largest_diagonal = 0.0;
    for (int row = 0; row < dofs; ++row) {
        const int reduced_row = row_of_dof[row];
        for (int at = stiffness.row_start[row]; at < stiffness.row_start[row + 1]; ++at) {
            const int column = stiffness.col_index[at];
            const double value = stiffness.values[at];
            if (value == 0.0) continue;
            if (row == column) largest_diagonal = dmax(largest_diagonal, fabs(value));
            if (reduced_row < 0) continue;
            const int reduced_column = row_of_dof[column];
            if (reduced_column >= 0) {
                push_triplet(&triplets, reduced_row, reduced_column, value);
                continue;
            }
            rhs[reduced_row] -= value * out->prescribed.items[column];
        }
        if (reduced_row >= 0) rhs[reduced_row] += load.items[row];
    }

    // Multi-point constraints, written as rows of C over the free
    // degrees of freedom. A term on a prescribed degree of freedom is
    // known, so it moves to the constraint's own right-hand side.
    for (size_t i = 0; i < count; ++i) {
        const FemMultiPointConstraint *constraint = &constraints[i];
        const size_t begin = c_terms.len;
        double value = constraint->value;
        for (size_t t = 0; t < constraint->terms.len; ++t) {
            const FemConstraintTerm *term = &constraint->terms.items[t];
            if (term->node < 0 || term->node >= node_count || term->axis < 0 || term->axis > 2) {
                str_set(error, sv_from_cstr("the constraint '"));
                str_append(error, str_view(&constraint->label));
                str_append_cstr(error, "' names a degree of freedom that does not exist");
                goto done;
            }
            const int dof = term->node * 3 + term->axis;
            if (out->fixed.items[dof]) {
                value -= term->coefficient * out->prescribed.items[dof];
                continue;
            }
            const CTerm c = {row_of_dof[dof], term->coefficient};
            array_push(&c_terms, c);
        }
        if (c_terms.len == begin) {
            // Every term was prescribed, so the constraint is either
            // already satisfied or already violated, and neither is
            // something to add an equation about.
            if (fabs(value) > 1e-9) {
                str_set(error, sv_from_cstr("the constraint '"));
                str_append(error, str_view(&constraint->label));
                str_append_cstr(error,
                                "' involves only prescribed degrees of freedom and they do not satisfy "
                                "it, so the model is over-constrained and has no solution");
                goto done;
            }
            continue;
        }
        const CRow row = {begin, c_terms.len};
        array_push(&c_rows, row);
        array_push(&c_values, value);
    }

    if (c_rows.len == 0 || options->mpc == FEM_MPC_PENALTY) {
        const double penalty = largest_diagonal * options->penalty_scale;
        for (size_t i = 0; i < c_rows.len; ++i) {
            // K + penalty * C^T C, and f + penalty * C^T g.
            for (size_t a = c_rows.items[i].begin; a < c_rows.items[i].end; ++a) {
                const CTerm ta = c_terms.items[a];
                rhs[ta.column] += penalty * ta.coefficient * c_values.items[i];
                for (size_t b = c_rows.items[i].begin; b < c_rows.items[i].end; ++b) {
                    const CTerm tb = c_terms.items[b];
                    push_triplet(&triplets, ta.column, tb.column, penalty * ta.coefficient * tb.coefficient);
                }
            }
        }
        num_csr_from_triplets(free_count, free_count, triplets.items, triplets.len, &out->matrix);
        array_resize(&out->rhs, (size_t)free_count);
        memcpy(out->rhs.items, rhs, (size_t)free_count * sizeof *rhs);
        ok = true;
        goto done;
    }

    {
        // LAGRANGE: [[K, C^T], [C, 0]] with the constraint values below the
        // loads. Symmetric, indefinite, and one row larger per constraint.
        //
        // THE CONSTRAINT ROWS ARE SCALED BY THE STIFFNESS, and without that
        // the system is unfactorable for a reason that has nothing to do with
        // it being wrong. A constraint row's coefficients are of order one
        // while the stiffness is of order 1e11, so after the stiffness block
        // is eliminated the multiplier's own pivot is the Schur complement
        // -C K^-1 C^T, of order 1e-11. A factorization that rejects a pivot
        // small relative to the *largest* diagonal then refuses a perfectly
        // well-posed saddle point, and says "an unrestrained rigid-body mode
        // is the usual cause", which it is, and it was not this time.
        //
        // Multiplying each constraint equation through by the largest
        // diagonal changes nothing mathematically -- it is the same equation
        // -- and brings the multiplier's pivot to the same order as the rest,
        // at the cost of the multiplier itself now being the force divided by
        // that scale. Nothing here reads the multipliers, and
        // fem_system_expand ignores their rows.
        const double row_scale = largest_diagonal > 0.0 ? largest_diagonal : 1.0;
        const int size = free_count + (int)c_rows.len;
        array_resize(&out->rhs, (size_t)size);
        memcpy(out->rhs.items, rhs, (size_t)free_count * sizeof *rhs);
        for (size_t i = 0; i < c_rows.len; ++i) {
            const int row = free_count + (int)i;
            array_push(&out->dof_of_row, -1);
            for (size_t t = c_rows.items[i].begin; t < c_rows.items[i].end; ++t) {
                const CTerm term = c_terms.items[t];
                push_triplet(&triplets, row, term.column, term.coefficient * row_scale);
                push_triplet(&triplets, term.column, row, term.coefficient * row_scale);
            }
            out->rhs.items[free_count + (int)i] = c_values.items[i] * row_scale;
        }
        out->multipliers = (int)c_rows.len;
        num_csr_from_triplets(size, size, triplets.items, triplets.len, &out->matrix);
        ok = true;
    }

done:
    fem_sparsity_pattern_free(&pattern);
    num_csr_free(&stiffness);
    array_free(&load);
    free(row_of_dof);
    free(rhs);
    array_free(&triplets);
    array_free(&c_rows);
    array_free(&c_terms);
    array_free(&c_values);
    return ok;
}

bool fem_reactions(const FemAnalysisModel *model, const FemSparsityPattern *pattern, const double *displacement,
                   size_t count, CadVec3s *out, Str *error) {
    NumCsr stiffness = NUM_CSR_INIT;
    if (!fem_assemble_stiffness_pattern(model, pattern, &stiffness, error)) return false;
    if ((int)count != pattern->dofs) {
        num_csr_free(&stiffness);
        str_set(error, sv_from_cstr("the displacement vector does not cover the model's degrees of freedom"));
        return false;
    }
    NumDoubles product = {NULL, 0, 0};
    num_csr_multiply(&stiffness, displacement, count, &product);
    CadDoubles load = {NULL, 0, 0};
    fem_assemble_loads(model, &load);
    array_clear(out);
    array_resize(out, model->nodes.len);
    for (int node = 0; node < fem_analysis_model_node_count(model); ++node) {
        out->items[node] = cad_v3(product.items[node * 3 + 0] - load.items[node * 3 + 0],
                                  product.items[node * 3 + 1] - load.items[node * 3 + 1],
                                  product.items[node * 3 + 2] - load.items[node * 3 + 2]);
    }
    array_free(&product);
    array_free(&load);
    num_csr_free(&stiffness);
    return true;
}
