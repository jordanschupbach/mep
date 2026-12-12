#include "fem_contact.h"

#include <math.h>

#include "base/array.h"

static double dmax(double a, double b) { return (a < b) ? b : a; }

void fem_contact_set_free(FemContactSet *c) {
    array_free(&c->planes);
    array_free(&c->nodes);
}

int fem_add_contact(const FemAnalysisModel *model, const FemContactSet *contact, double penalty,
                    const double *displacement, double *force, FemTriplets *tangent, double *out_worst_penetration) {
    int touching = 0;
    if (out_worst_penetration != NULL) *out_worst_penetration = 0.0;
    const int node_count = fem_analysis_model_node_count(model);
    for (size_t k = 0; k < contact->nodes.len; ++k) {
        const int node = contact->nodes.items[k];
        if (node < 0 || node >= node_count) continue;
        const size_t at = (size_t)node;
        const CadVec3 moved = cad_v3(model->nodes.items[at].x + displacement[at * 3 + 0],
                                     model->nodes.items[at].y + displacement[at * 3 + 1],
                                     model->nodes.items[at].z + displacement[at * 3 + 2]);
        for (size_t p = 0; p < contact->planes.len; ++p) {
            const FemRigidPlane *plane = &contact->planes.items[p];
            const CadVec3 normal = cad_v3_normalized(plane->normal);
            const double gap = cad_v3_dot(cad_v3_sub(moved, plane->point), normal);
            // THE INEQUALITY IS THE WHOLE DIFFICULTY. A node above the
            // plane contributes nothing at all -- no force, no stiffness,
            // not even a small one -- and the instant it crosses, it
            // contributes both. That discontinuity is why a contact solve
            // is not merely a nonlinear one, and why the active set is
            // reported rather than assumed to have settled.
            if (gap >= 0.0) continue;
            ++touching;
            if (out_worst_penetration != NULL) {
                *out_worst_penetration = dmax(*out_worst_penetration, -gap);
            }
            // THE SIGN IS THE ONE THE TANGENT BELOW IS THE DERIVATIVE OF,
            // and getting that wrong is not a sign error, it is a
            // different method. The penalty is an energy, penalty*gap^2/2
            // for a penetrating node, so the internal force is its
            // derivative, penalty*gap along the normal -- pointing *into*
            // the plane, because gap is negative -- and the stiffness is
            // its derivative in turn, penalty*n(x)n. Written with the
            // force flipped and the stiffness not, Newton takes steps
            // computed from a matrix that is not the slope of the thing
            // it is driving to zero: it stalled at a fixed residual of
            // 3.9e-01 N and halved the increment six times over. The
            // residual, f_ext - f_int, then comes out along +n, which is
            // the plane pushing the node back out, as it must.
            const CadVec3 push = cad_v3_scale(normal, penalty * gap);
            if (force != NULL) {
                force[at * 3 + 0] += push.x;
                force[at * 3 + 1] += push.y;
                force[at * 3 + 2] += push.z;
            }
            if (tangent == NULL) continue;
            const double direction[3] = {normal.x, normal.y, normal.z};
            for (int i = 0; i < 3; ++i) {
                for (int j = 0; j < 3; ++j) {
                    const double value = penalty * direction[i] * direction[j];
                    if (value == 0.0) continue;
                    const NumTriplet t = {node * 3 + i, node * 3 + j, value};
                    array_push(tangent, t);
                }
            }
        }
    }
    return touching;
}
