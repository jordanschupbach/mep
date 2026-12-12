// Mesh/material/transform extraction from .blend files. See blend_scene.h.

#include "blend_scene.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "blend_file.h"

// Column-major like Blender's float[4][4]: m[col][row].
typedef struct Mat4 {
    double m[4][4];
} Mat4;

static Mat4 Identity4(void) {
    Mat4 r = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
    return r;
}

static Mat4 Mul(const Mat4 *a, const Mat4 *b) {
    Mat4 r = Identity4();
    for (int c = 0; c < 4; c++) {
        for (int row = 0; row < 4; row++) {
            double s = 0.0;
            for (int k = 0; k < 4; k++) s += a->m[k][row] * b->m[c][k];
            r.m[c][row] = s;
        }
    }
    return r;
}

typedef struct Mat3 {
    double m[3][3];  // [col][row]
} Mat3;

static Mat3 Mul3(const Mat3 *a, const Mat3 *b) {
    Mat3 r;
    memset(&r, 0, sizeof r);
    for (int c = 0; c < 3; c++) {
        for (int row = 0; row < 3; row++) {
            double s = 0.0;
            for (int k = 0; k < 3; k++) s += a->m[k][row] * b->m[c][k];
            r.m[c][row] = s;
        }
    }
    return r;
}

static Mat3 Identity3(void) {
    Mat3 r = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    return r;
}

static Mat3 AxisRotation(int axis, double angle) {
    const double c = cos(angle), s = sin(angle);
    Mat3 r = Identity3();
    // Standard right-handed rotations, stored column-major.
    if (axis == 0) {
        r.m[1][1] = c;
        r.m[1][2] = s;
        r.m[2][1] = -s;
        r.m[2][2] = c;
    } else if (axis == 1) {
        r.m[0][0] = c;
        r.m[0][2] = -s;
        r.m[2][0] = s;
        r.m[2][2] = c;
    } else {
        r.m[0][0] = c;
        r.m[0][1] = s;
        r.m[1][0] = -s;
        r.m[1][1] = c;
    }
    return r;
}

// Blender rotation modes 1..6 are Euler orders XYZ, XZY, YXZ, YZX, ZXY,
// ZYX; the first axis named is applied first.
static Mat3 EulerToMat3(const double e[3], int mode) {
    static const int kOrders[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
    const int *o = kOrders[(mode >= 1 && mode <= 6) ? mode - 1 : 0];
    Mat3 r = AxisRotation(o[0], e[o[0]]);
    Mat3 a = AxisRotation(o[1], e[o[1]]);
    r = Mul3(&a, &r);
    a = AxisRotation(o[2], e[o[2]]);
    r = Mul3(&a, &r);
    return r;
}

static Mat3 QuatToMat3(double w, double x, double y, double z) {
    const double n = sqrt(w * w + x * x + y * y + z * z);
    if (n < 1e-12) return Identity3();
    w /= n;
    x /= n;
    y /= n;
    z /= n;
    Mat3 r;
    r.m[0][0] = 1 - 2 * (y * y + z * z);
    r.m[0][1] = 2 * (x * y + w * z);
    r.m[0][2] = 2 * (x * z - w * y);
    r.m[1][0] = 2 * (x * y - w * z);
    r.m[1][1] = 1 - 2 * (x * x + z * z);
    r.m[1][2] = 2 * (y * z + w * x);
    r.m[2][0] = 2 * (x * z + w * y);
    r.m[2][1] = 2 * (y * z - w * x);
    r.m[2][2] = 1 - 2 * (x * x + y * y);
    return r;
}

static Mat3 AxisAngleToMat3(const double axis[3], double angle) {
    const double n = sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    if (n < 1e-12) return Identity3();
    const double h = angle * 0.5;
    const double s = sin(h) / n;
    return QuatToMat3(cos(h), axis[0] * s, axis[1] * s, axis[2] * s);
}

static double Det3(const Mat4 *m) {
    return m->m[0][0] * (m->m[1][1] * m->m[2][2] - m->m[2][1] * m->m[1][2]) -
           m->m[1][0] * (m->m[0][1] * m->m[2][2] - m->m[2][1] * m->m[0][2]) +
           m->m[2][0] * (m->m[0][1] * m->m[1][2] - m->m[1][1] * m->m[0][2]);
}

// Inverse-transpose of the upper 3x3 (cofactor matrix; scale does not
// matter since normals are renormalised).
static Mat3 NormalMatrix(const Mat4 *m) {
    Mat3 n;
    // cofactor(r, c) of the row-major matrix A[r][c] = m[c][r]; the
    // inverse-transpose equals cofactor / det, so map cofactors straight
    // into column-major storage: n[c][r] = cof(r, c).
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) {
            const int r1 = (r + 1) % 3, r2 = (r + 2) % 3, c1 = (c + 1) % 3, c2 = (c + 2) % 3;
            n.m[c][r] = m->m[c1][r1] * m->m[c2][r2] - m->m[c2][r1] * m->m[c1][r2];
        }
    }
    return n;
}

static BlendView NoView(void) {
    BlendView v = {NULL, NULL, 0, 0};
    return v;
}

// A string field read through `v`, compared with `want`.
static bool StrFieldIs(BlendView v, const char *field, const char *want) {
    Str s = STR_INIT;
    blend_view_str(v, field, &s);
    const bool eq = sv_eq_cstr(str_view(&s), want);
    str_free(&s);
    return eq;
}

// An ID's display name: ID.name minus its two-letter type code.
static void IdName(BlendView v, Str *out) {
    Str n = STR_INIT;
    blend_view_str(blend_view_sub(v, "id"), "name", &n);
    if (n.len > 2) str_append_n(out, n.ptr + 2, n.len - 2);
    else str_append(out, str_view(&n));
    str_free(&n);
}

// Attribute kinds, independent of which storage system the file uses.
typedef enum Kind { KIND_UNKNOWN, KIND_BOOL, KIND_INT8, KIND_INT32, KIND_INT32X2, KIND_FLOAT, KIND_FLOAT2, KIND_FLOAT3 } Kind;

static size_t KindSize(Kind k) {
    switch (k) {
        case KIND_BOOL:
        case KIND_INT8:
            return 1;
        case KIND_INT32:
        case KIND_FLOAT:
            return 4;
        case KIND_INT32X2:
        case KIND_FLOAT2:
            return 8;
        case KIND_FLOAT3:
            return 12;
        case KIND_UNKNOWN:
            break;
    }
    return 0;
}

enum { kPoint = 0, kEdge = 1, kFace = 2, kCorner = 3, kTessFace = 100 };

typedef struct Attr {
    Str name;
    int domain;
    Kind kind;
    int cd_type;                     // CustomData layer type, -1 for AttributeStorage
    const BlendStruct *layout;       // legacy struct layers (MVert, MPoly, ...)
    size_t offset;                   // absolute file offset of element 0
    size_t count;                    // elements available
    size_t stride;
    bool single;                     // one value for every element
    int active_rnd;
} Attr;

typedef ARRAY(Attr) AttrList;
typedef ARRAY(uint32_t) U32List;
typedef ARRAY(int) IntList;
typedef ARRAY(uint8_t) U8List;
typedef ARRAY(BlendView) ViewList;

static Attr NewAttr(void) {
    Attr a;
    memset(&a, 0, sizeof a);
    a.domain = -1;
    a.cd_type = -1;
    return a;
}

static void AttrsFree(AttrList *l) {
    for (size_t i = 0; i < l->len; i++) str_free(&l->items[i].name);
    array_free(l);
}

typedef struct Geometry {
    bool ok;
    BlendFloats pos;        // 3 per vertex
    U32List face_start;     // faces + 1
    U32List corner_vert;    // per corner
    BlendFloats corner_uv;  // 2 per corner, or empty
    IntList face_mat;       // per face
    U8List face_smooth;     // per face
} Geometry;

static size_t Faces(const Geometry *g) { return g->face_start.len == 0 ? 0 : g->face_start.len - 1; }

static void GeometryFree(Geometry *g) {
    array_free(&g->pos);
    array_free(&g->face_start);
    array_free(&g->corner_vert);
    array_free(&g->corner_uv);
    array_free(&g->face_mat);
    array_free(&g->face_smooth);
}

typedef struct Extractor {
    const BlendFile *f;
    StrView base_dir;
    BlendScene *out;
    IntMap materials;       // key -> int
    IntMap world_cache;     // object offset -> Mat4
    IntMap geometry_cache;  // mesh offset -> Geometry *
} Extractor;

static void Warn(Extractor *x, StrView w) {
    for (size_t i = 0; i < x->out->warnings.len; i++)
        if (sv_eq(str_view(&x->out->warnings.items[i]), w)) return;
    strlist_push(&x->out->warnings, w);
}

static void WarnObject(Extractor *x, const Str *obname, const char *what) {
    Str w = STR_INIT;
    str_append_cstr(&w, "object ");
    str_append(&w, str_view(obname));
    str_append_cstr(&w, what);
    Warn(x, str_view(&w));
    str_free(&w);
}

static void StringAt(const Extractor *x, uint64_t ptr, size_t group, size_t max, Str *out) {
    size_t inner = 0;
    const BlendBlock *b = blend_file_block_for(x->f, ptr, group, &inner, false);
    if (!b) return;
    const size_t avail = b->len - inner;
    blend_read_string(x->f, b->offset + inner, max < avail ? max : avail, out);
}

// Byte range a pointer refers to: (absolute offset, bytes available).
static bool Range(const Extractor *x, uint64_t ptr, size_t group, size_t *offset, size_t *avail) {
    size_t inner = 0;
    const BlendBlock *b = blend_file_block_for(x->f, ptr, group, &inner, false);
    if (!b) return false;
    *offset = b->offset + inner;
    *avail = b->len - inner;
    return true;
}

// ---- transforms -------------------------------------------------

static Mat4 Local(BlendView ob) {
    double loc[3], scale[3], rot[3], drot[3];
    for (size_t i = 0; i < 3; i++) {
        loc[i] = blend_view_float(ob, "loc", 0.0, i) + blend_view_float(ob, "dloc", 0.0, i);
        double s = blend_view_float(ob, "size", 1.0, i);
        if (blend_view_has(ob, "dscale")) {
            s *= blend_view_float(ob, "dscale", 1.0, i);
        } else if (blend_view_has(ob, "dsize")) {
            s += blend_view_float(ob, "dsize", 0.0, i);
        }
        scale[i] = s;
        rot[i] = blend_view_float(ob, "rot", 0.0, i);
        drot[i] = blend_view_float(ob, "drot", 0.0, i);
    }
    const int mode = blend_view_has(ob, "rotmode") ? (int)blend_view_int(ob, "rotmode", 1, 0) : 1;
    Mat3 r, d;
    if (mode > 0) {
        r = EulerToMat3(rot, mode);
        d = EulerToMat3(drot, mode);
    } else if (mode == -1) {
        double axis[3], daxis[3];
        for (size_t i = 0; i < 3; i++) {
            axis[i] = blend_view_float(ob, "rotAxis", i == 1 ? 1.0 : 0.0, i);
            daxis[i] = blend_view_float(ob, "drotAxis", i == 1 ? 1.0 : 0.0, i);
        }
        r = AxisAngleToMat3(axis, blend_view_float(ob, "rotAngle", 0.0, 0));
        d = AxisAngleToMat3(daxis, blend_view_float(ob, "drotAngle", 0.0, 0));
    } else {
        r = QuatToMat3(blend_view_float(ob, "quat", 1.0, 0), blend_view_float(ob, "quat", 0.0, 1), blend_view_float(ob, "quat", 0.0, 2),
                       blend_view_float(ob, "quat", 0.0, 3));
        d = QuatToMat3(blend_view_float(ob, "dquat", 1.0, 0), blend_view_float(ob, "dquat", 0.0, 1),
                       blend_view_float(ob, "dquat", 0.0, 2), blend_view_float(ob, "dquat", 0.0, 3));
    }
    const Mat3 rs = Mul3(&d, &r);
    Mat4 m = Identity4();
    for (size_t c = 0; c < 3; c++) {
        for (size_t row = 0; row < 3; row++) m.m[c][row] = rs.m[c][row] * scale[c];
        m.m[c][3] = 0.0;
    }
    for (size_t row = 0; row < 3; row++) m.m[3][row] = loc[row];
    m.m[3][3] = 1.0;
    return m;
}

static Mat4 World(Extractor *x, BlendView ob, int depth) {
    const Mat4 *cached = (const Mat4 *)intmap_get(&x->world_cache, ob.offset);
    if (cached) return *cached;
    Mat4 w = Local(ob);
    const uint64_t parent = blend_view_ptr(ob, "parent", 0);
    if (parent != 0 && depth < 64) {
        BlendView pv = blend_view_at_address(x->f, parent, ob.group, "Object");
        if (blend_view_valid(pv)) {
            const int partype = (int)blend_view_int(ob, "partype", 0, 0) & 0x0F;  // PARTYPE mask
            if (partype != 0) Warn(x, SV_LIT("objects parented to bones/vertices are placed relative to the parent object"));
            Mat4 pinv;
            for (size_t c = 0; c < 4; c++) {
                for (size_t row = 0; row < 4; row++) pinv.m[c][row] = blend_view_float(ob, "parentinv", c == row ? 1.0 : 0.0, c * 4 + row);
            }
            const Mat4 pw = World(x, pv, depth + 1);
            const Mat4 a = Mul(&pw, &pinv);
            w = Mul(&a, &w);
        }
    }
    *(Mat4 *)intmap_put(&x->world_cache, ob.offset, NULL) = w;
    return w;
}

// ---- attributes --------------------------------------------------

static void Attributes(const Extractor *x, BlendView me, AttrList *attrs) {
    const BlendFile *f = x->f;
    // Blender 5.x: Mesh.attribute_storage.
    BlendView storage = blend_view_sub(me, "attribute_storage");
    if (blend_view_valid(storage)) {
        const int64_t n = blend_view_int(storage, "dna_attributes_num", 0, 0);
        BlendView a0 = blend_view_at_address(f, blend_view_ptr(storage, "dna_attributes", 0), me.group, "Attribute");
        for (int64_t i = 0; blend_view_valid(a0) && i < n; i++) {
            BlendView a = blend_view_at(a0, (size_t)i);
            if (!blend_view_valid(a)) break;
            Attr at = NewAttr();
            StringAt(x, blend_view_ptr(a, "name", 0), me.group, 256, &at.name);
            at.domain = (int)blend_view_int(a, "domain", 0, 0);
            switch (blend_view_int(a, "data_type", -1, 0)) {
                case 0: at.kind = KIND_BOOL; break;
                case 1: at.kind = KIND_INT8; break;
                case 3: at.kind = KIND_INT32; break;
                case 4: at.kind = KIND_INT32X2; break;
                case 5: at.kind = KIND_FLOAT; break;
                case 6: at.kind = KIND_FLOAT2; break;
                case 7: at.kind = KIND_FLOAT3; break;
                default: at.kind = KIND_UNKNOWN; break;
            }
            uint64_t data_ptr;
            size_t want;
            if (blend_view_int(a, "storage_type", 0, 0) == 0) {
                BlendView arr = blend_view_at_address(f, blend_view_ptr(a, "data", 0), me.group, "AttributeArray");
                data_ptr = blend_view_ptr(arr, "data", 0);
                const int64_t size = blend_view_int(arr, "size", 0, 0);
                want = (size_t)(size > 0 ? size : 0);
            } else {
                BlendView single = blend_view_at_address(f, blend_view_ptr(a, "data", 0), me.group, "AttributeSingle");
                data_ptr = blend_view_ptr(single, "data", 0);
                want = 1;
                at.single = true;
            }
            at.stride = KindSize(at.kind);
            size_t avail = 0;
            if (at.stride == 0 || !Range(x, data_ptr, me.group, &at.offset, &avail)) {
                str_free(&at.name);
                continue;
            }
            const size_t fit = avail / at.stride;
            at.count = want < fit ? want : fit;
            array_push(attrs, at);
        }
    }
    // Blender 2.4x-4.x: CustomData layers.
    static const struct {
        const char *field;
        int domain;
    } kData[] = {{"vdata", kPoint}, {"edata", kEdge}, {"pdata", kFace}, {"ldata", kCorner}, {"fdata", kTessFace}};
    for (size_t d = 0; d < sizeof kData / sizeof kData[0]; d++) {
        BlendView data = blend_view_sub(me, kData[d].field);
        if (!blend_view_valid(data)) continue;
        const int64_t n = blend_view_int(data, "totlayer", 0, 0);
        BlendView l0 = blend_view_at_address(f, blend_view_ptr(data, "layers", 0), me.group, "CustomDataLayer");
        for (int64_t i = 0; blend_view_valid(l0) && i < n; i++) {
            BlendView l = blend_view_at(l0, (size_t)i);
            if (!blend_view_valid(l)) break;
            Attr at = NewAttr();
            blend_view_str(l, "name", &at.name);
            at.domain = kData[d].domain;
            at.cd_type = (int)blend_view_int(l, "type", -1, 0);
            at.active_rnd = (int)blend_view_int(l, "active_rnd", 0, 0);
            switch (at.cd_type) {
                case 10: at.kind = KIND_FLOAT; break;
                case 11: at.kind = KIND_INT32; break;
                case 45: at.kind = KIND_INT8; break;
                case 46: at.kind = KIND_INT32X2; break;
                case 48: at.kind = KIND_FLOAT3; break;
                case 49: at.kind = KIND_FLOAT2; break;
                case 50: at.kind = KIND_BOOL; break;
                default: at.kind = KIND_UNKNOWN; break;
            }
            const uint64_t data_ptr = blend_view_ptr(l, "data", 0);
            size_t inner = 0;
            const BlendBlock *b = blend_file_block_for(f, data_ptr, me.group, &inner, false);
            if (!b) {
                str_free(&at.name);
                continue;
            }
            at.offset = b->offset + inner;
            const size_t avail = b->len - inner;
            if (at.kind != KIND_UNKNOWN) {
                at.stride = KindSize(at.kind);
            } else {
                // Legacy struct layers: MVert, MPoly, MLoop, MLoopUV, MFace, MTFace.
                at.layout = blend_file_struct_of(f, b);
                if (!at.layout || at.layout->size == 0) {
                    str_free(&at.name);
                    continue;
                }
                at.stride = at.layout->size;
            }
            at.count = avail / at.stride;
            array_push(attrs, at);
        }
    }
}

static const Attr *FindAttr(const AttrList *attrs, const char *name, int domain, Kind kind) {
    for (size_t i = 0; i < attrs->len; i++) {
        const Attr *a = &attrs->items[i];
        if (sv_eq_cstr(str_view(&a->name), name) && a->domain == domain && a->kind == kind) return a;
    }
    return NULL;
}

static const Attr *FindLayer(const AttrList *attrs, int domain, int cd_type) {
    for (size_t i = 0; i < attrs->len; i++) {
        const Attr *a = &attrs->items[i];
        if (a->domain == domain && a->cd_type == cd_type) return a;
    }
    return NULL;
}

static size_t Elem(const Attr *a, size_t i) { return a->offset + (a->single ? 0 : i) * a->stride; }

// Struct-array view for a legacy pointer field (Mesh.mvert etc.) or,
// failing that, a CustomData layer of type `cd_type`.
static BlendView LegacyArray(const Extractor *x, BlendView me, const char *field, const char *type, const AttrList *attrs, int domain,
                             int cd_type, size_t need, size_t *count) {
    size_t inner = 0;
    const uint64_t ptr = blend_view_ptr(me, field, 0);
    const BlendStruct *st = blend_file_find_struct(x->f, sv_from_cstr(type));
    if (!st || st->size == 0) return NoView();
    const BlendBlock *b = ptr ? blend_file_block_for(x->f, ptr, me.group, &inner, false) : NULL;
    if (b) {
        const size_t n = (b->len - inner) / st->size;
        if (n >= need) {
            *count = n;
            return blend_view(x->f, st, b->offset + inner, me.group);
        }
    }
    const Attr *a = FindLayer(attrs, domain, cd_type);
    if (a && a->layout == st && a->count >= need) {
        *count = a->count;
        return blend_view(x->f, st, a->offset, me.group);
    }
    return NoView();
}

static size_t NonNegative(int64_t v) { return (size_t)(v > 0 ? v : 0); }

// std::clamp(v, lo, hi).
static int ClampInt(int v, int lo, int hi) { return v < lo ? lo : hi < v ? hi : v; }

// ---- geometry -----------------------------------------------------

static Geometry ReadGeometry(Extractor *x, BlendView me, const Str *obname) {
    const BlendFile *f = x->f;
    Geometry g;
    memset(&g, 0, sizeof g);
    AttrList attrs = ARRAY_INIT;
    Attributes(x, me, &attrs);
    const size_t nv = NonNegative(blend_view_int(me, "totvert", 0, 0));
    const size_t npoly = NonNegative(blend_view_int(me, "totpoly", 0, 0));
    const size_t nloop = NonNegative(blend_view_int(me, "totloop", 0, 0));
    const size_t ntess = NonNegative(blend_view_int(me, "totface", 0, 0));
    if (nv == 0) goto out;

    {
        // Positions.
        const Attr *p = FindAttr(&attrs, "position", kPoint, KIND_FLOAT3);
        if (p && p->count >= nv) {
            array_resize(&g.pos, nv * 3);
            for (size_t i = 0; i < nv; i++) {
                for (size_t k = 0; k < 3; k++) g.pos.items[i * 3 + k] = blend_read_float(f, Elem(p, i) + 4 * k);
            }
        } else {
            size_t n = 0;
            BlendView mv = LegacyArray(x, me, "mvert", "MVert", &attrs, kPoint, 0, nv, &n);
            if (!blend_view_valid(mv)) {
                WarnObject(x, obname, ": mesh has no readable vertex positions");
                goto out;
            }
            array_resize(&g.pos, nv * 3);
            for (size_t i = 0; i < nv; i++) {
                BlendView v = blend_view_at(mv, i);
                for (size_t k = 0; k < 3; k++) g.pos.items[i * 3 + k] = (float)blend_view_float(v, "co", 0.0, k);
            }
        }
    }

    // Faces.
    uint64_t offsets_ptr = blend_view_ptr(me, "poly_offset_indices", 0);
    if (!offsets_ptr) offsets_ptr = blend_view_ptr(me, "face_offset_indices", 0);
    const Attr *corner_vert = FindAttr(&attrs, ".corner_vert", kCorner, KIND_INT32);
    bool have_faces = false;
    if (npoly > 0 && offsets_ptr && corner_vert && corner_vert->count >= nloop) {
        size_t off = 0, avail = 0;
        if (Range(x, offsets_ptr, me.group, &off, &avail) && avail >= (npoly + 1) * 4) {
            array_resize(&g.face_start, npoly + 1);
            for (size_t i = 0; i <= npoly; i++) g.face_start.items[i] = (uint32_t)blend_read_signed(f, off + 4 * i, 4);
            array_resize(&g.corner_vert, nloop);
            for (size_t i = 0; i < nloop; i++) g.corner_vert.items[i] = (uint32_t)blend_read_signed(f, Elem(corner_vert, i), 4);
            array_resize(&g.face_mat, npoly);
            array_resize(&g.face_smooth, npoly);
            for (size_t i = 0; i < npoly; i++) g.face_smooth.items[i] = 1;
            have_faces = true;
        }
    }
    if (!have_faces && npoly > 0) {
        size_t np = 0, nl = 0;
        BlendView mp = LegacyArray(x, me, "mpoly", "MPoly", &attrs, kFace, 25, npoly, &np);
        BlendView ml = LegacyArray(x, me, "mloop", "MLoop", &attrs, kCorner, 26, nloop, &nl);
        if (blend_view_valid(mp) && blend_view_valid(ml)) {
            array_resize(&g.face_start, npoly + 1);
            array_resize(&g.face_mat, npoly);
            array_resize(&g.face_smooth, npoly);
            // MPoly stores (loopstart, totloop); faces are normally
            // contiguous but keep corners in face order regardless.
            array_clear(&g.corner_vert);
            for (size_t i = 0; i < npoly; i++) {
                BlendView p = blend_view_at(mp, i);
                const int64_t start = blend_view_int(p, "loopstart", 0, 0);
                const int64_t count = blend_view_int(p, "totloop", 0, 0);
                g.face_start.items[i] = (uint32_t)g.corner_vert.len;
                for (int64_t k = 0; k < count; k++) {
                    const int64_t li = start + k;
                    if (li < 0 || (size_t)li >= nloop) break;
                    array_push(&g.corner_vert, (uint32_t)blend_view_int(blend_view_at(ml, (size_t)li), "v", 0, 0));
                }
                g.face_mat.items[i] = (int)blend_view_int(p, "mat_nr", 0, 0);
                g.face_smooth.items[i] = (uint8_t)(blend_view_int(p, "flag", 0, 0) & 1);
            }
            g.face_start.items[npoly] = (uint32_t)g.corner_vert.len;
            have_faces = true;
            // UVs: the active MLoopUV layer (Mesh.mloopuv points at it
            // in 2.6x-2.7x), remapped to our corner order.
            size_t nuv = 0;
            BlendView uv = LegacyArray(x, me, "mloopuv", "MLoopUV", &attrs, kCorner, 16, nloop, &nuv);
            if (!blend_view_valid(uv)) {
                // Pick the active-render MLoopUV layer.
                const Attr *first = NULL;
                size_t nlayers = 0;
                for (size_t i = 0; i < attrs.len; i++) {
                    const Attr *a = &attrs.items[i];
                    if (a->domain == kCorner && a->cd_type == 16 && a->count >= nloop) {
                        if (!first) first = a;
                        nlayers++;
                    }
                }
                if (first) {
                    const size_t pick = (size_t)ClampInt(first->active_rnd, 0, (int)nlayers - 1);
                    size_t seen = 0;
                    for (size_t i = 0; i < attrs.len; i++) {
                        const Attr *a = &attrs.items[i];
                        if (!(a->domain == kCorner && a->cd_type == 16 && a->count >= nloop)) continue;
                        if (seen++ == pick) {
                            uv = blend_view(f, a->layout, a->offset, me.group);
                            break;
                        }
                    }
                }
            }
            if (blend_view_valid(uv) && blend_view_has(uv, "uv")) {
                array_reserve(&g.corner_uv, g.corner_vert.len * 2);
                for (size_t i = 0; i < npoly; i++) {
                    BlendView p = blend_view_at(mp, i);
                    const int64_t start = blend_view_int(p, "loopstart", 0, 0);
                    const size_t count = g.face_start.items[i + 1] - g.face_start.items[i];
                    for (size_t k = 0; k < count; k++) {
                        BlendView e = blend_view_at(uv, (size_t)start + k);
                        array_push(&g.corner_uv, (float)blend_view_float(e, "uv", 0.0, 0));
                        array_push(&g.corner_uv, (float)blend_view_float(e, "uv", 0.0, 1));
                    }
                }
            }
        }
    }
    if (!have_faces && ntess > 0) {
        size_t nf = 0;
        BlendView mf = LegacyArray(x, me, "mface", "MFace", &attrs, kTessFace, 4, ntess, &nf);
        if (blend_view_valid(mf)) {
            size_t nt = 0;
            BlendView tf = LegacyArray(x, me, "mtface", "MTFace", &attrs, kTessFace, 5, ntess, &nt);
            array_push(&g.face_start, 0);
            for (size_t i = 0; i < ntess; i++) {
                BlendView fc = blend_view_at(mf, i);
                const uint32_t v[4] = {(uint32_t)blend_view_int(fc, "v1", 0, 0), (uint32_t)blend_view_int(fc, "v2", 0, 0),
                                       (uint32_t)blend_view_int(fc, "v3", 0, 0), (uint32_t)blend_view_int(fc, "v4", 0, 0)};
                const size_t n = v[3] != 0 ? 4 : 3;
                for (size_t k = 0; k < n; k++) {
                    array_push(&g.corner_vert, v[k]);
                    if (blend_view_valid(tf)) {
                        BlendView t = blend_view_at(tf, i);
                        array_push(&g.corner_uv, (float)blend_view_float(t, "uv", 0.0, k * 2));
                        array_push(&g.corner_uv, (float)blend_view_float(t, "uv", 0.0, k * 2 + 1));
                    }
                }
                array_push(&g.face_start, (uint32_t)g.corner_vert.len);
                array_push(&g.face_mat, (int)blend_view_int(fc, "mat_nr", 0, 0));
                array_push(&g.face_smooth, (uint8_t)(blend_view_int(fc, "flag", 0, 0) & 1));
            }
            have_faces = true;
        }
    }
    if (!have_faces) {
        if (npoly > 0 || ntess > 0) WarnObject(x, obname, ": mesh faces could not be read");
        goto out;
    }
    {
        const size_t corners = g.corner_vert.len;
        const size_t faces = Faces(&g);

        // Modern per-face/per-corner attributes (override legacy fields).
        const Attr *mi = FindAttr(&attrs, "material_index", kFace, KIND_INT32);
        if (mi && (mi->single || mi->count >= faces)) {
            for (size_t i = 0; i < faces; i++) g.face_mat.items[i] = (int)blend_read_signed(f, Elem(mi, i), 4);
        }
        const Attr *sh = FindAttr(&attrs, "sharp_face", kFace, KIND_BOOL);
        if (sh && (sh->single || sh->count >= faces)) {
            for (size_t i = 0; i < faces; i++) g.face_smooth.items[i] = blend_read_unsigned(f, Elem(sh, i), 1) ? 0 : 1;
        }
        if (g.corner_uv.len == 0) {
            const Attr **uvs = (const Attr **)xmalloc(xmul(attrs.len + 1, sizeof *uvs));
            size_t nuvs = 0;
            for (size_t i = 0; i < attrs.len; i++) {
                const Attr *a = &attrs.items[i];
                if (a->domain == kCorner && a->kind == KIND_FLOAT2 && !sv_starts_with(str_view(&a->name), SV_LIT(".")) && a->count >= corners)
                    uvs[nuvs++] = a;
            }
            if (nuvs > 0) {
                const Attr *pick = uvs[0];
                Str want = STR_INIT;
                StringAt(x, blend_view_ptr(me, "default_uv_map_attribute", 0), me.group, 256, &want);
                if (want.len == 0) StringAt(x, blend_view_ptr(me, "active_uv_map_attribute", 0), me.group, 256, &want);
                bool found = false;
                for (size_t i = 0; i < nuvs; i++) {
                    if (want.len > 0 && sv_eq(str_view(&uvs[i]->name), str_view(&want))) {
                        pick = uvs[i];
                        found = true;
                    }
                }
                str_free(&want);
                if (!found && uvs[0]->cd_type >= 0) pick = uvs[(size_t)ClampInt(uvs[0]->active_rnd, 0, (int)nuvs - 1)];
                array_resize(&g.corner_uv, corners * 2);
                for (size_t i = 0; i < corners; i++) {
                    g.corner_uv.items[i * 2] = blend_read_float(f, Elem(pick, i));
                    g.corner_uv.items[i * 2 + 1] = blend_read_float(f, Elem(pick, i) + 4);
                }
            }
            free(uvs);
        }
        if (g.corner_uv.len != 0 && g.corner_uv.len != corners * 2) array_clear(&g.corner_uv);

        // Validate indices.
        for (size_t i = 0; i < corners; i++) {
            if (g.corner_vert.items[i] >= nv) {
                WarnObject(x, obname, ": mesh has out-of-range vertex indices");
                GeometryFree(&g);
                goto out;
            }
        }
        for (size_t i = 0; i < faces; i++) {
            if (g.face_start.items[i] > g.face_start.items[i + 1] || g.face_start.items[i + 1] > corners) {
                WarnObject(x, obname, ": mesh has inconsistent face offsets");
                GeometryFree(&g);
                goto out;
            }
        }
        g.ok = true;
    }
out:
    AttrsFree(&attrs);
    return g;
}

// ---- materials ------------------------------------------------------

static void ReadImage(const Extractor *x, uint64_t ptr, size_t group, BlendSceneMaterial *m) {
    const BlendFile *f = x->f;
    BlendView im = blend_view_at_address(f, ptr, group, "Image");
    if (!blend_view_valid(im)) return;
    str_clear(&m->image_name);
    IdName(im, &m->image_name);
    Str path = STR_INIT;
    blend_view_str(im, blend_view_has(im, "filepath") ? "filepath" : "name", &path);
    for (size_t i = 0; i < path.len; i++)
        if (path.ptr[i] == '\\') path.ptr[i] = '/';
    if (sv_starts_with(str_view(&path), SV_LIT("//"))) {
        Str full = STR_INIT;
        if (x->base_dir.len == 0) str_push(&full, '.');
        else str_append(&full, x->base_dir);
        str_push(&full, '/');
        str_append_n(&full, path.ptr + 2, path.len - 2);
        str_free(&path);
        path = full;
    }
    str_free(&m->image_path);
    m->image_path = path;
    uint64_t pf = blend_view_ptr(im, "packedfile", 0);
    if (!pf) {
        BlendView ipf = blend_view_at_address(f, blend_view_ptr(blend_view_sub(im, "packedfiles"), "first", 0), im.group, "ImagePackedFile");
        pf = blend_view_ptr(ipf, "packedfile", 0);
    }
    BlendView packed = blend_view_at_address(f, pf, im.group, "PackedFile");
    if (blend_view_valid(packed)) {
        size_t off = 0, avail = 0;
        const int64_t size = blend_view_int(packed, "size", 0, 0);
        if (size > 0 && Range(x, blend_view_ptr(packed, "data", 0), packed.group, &off, &avail) && (size_t)size <= avail) {
            array_clear(&m->image_packed);
            array_reserve(&m->image_packed, (size_t)size);
            memcpy(m->image_packed.items, f->bytes.ptr + off, (size_t)size);
            m->image_packed.len = (size_t)size;
        }
    }
}

static void ListItems(BlendView list, const char *type, ViewList *out) {
    if (!blend_view_valid(list)) return;
    const BlendFile *f = list.file;
    uint64_t p = blend_view_ptr(list, "first", 0);
    const size_t group = list.group;
    for (int guard = 0; p != 0 && guard < 100000; guard++) {
        BlendView v = blend_view_at_address(f, p, group, type);
        if (!blend_view_valid(v)) break;
        array_push(out, v);
        p = blend_view_ptr(v, "next", 0);
    }
}

// The input socket of `node` named `ident` (by identifier, else by name
// when it has none), and its address; an invalid view and 0 if none.
static BlendView Socket(const Extractor *x, BlendView node, const char *ident, uint64_t *addr) {
    uint64_t p = blend_view_ptr(blend_view_sub(node, "inputs"), "first", 0);
    for (int guard = 0; p != 0 && guard < 1000; guard++) {
        BlendView s = blend_view_at_address(x->f, p, node.group, "bNodeSocket");
        if (!blend_view_valid(s)) break;
        Str id = STR_INIT;
        blend_view_str(s, "identifier", &id);
        const bool hit = sv_eq_cstr(str_view(&id), ident) || (id.len == 0 && StrFieldIs(s, "name", ident));
        str_free(&id);
        if (hit) {
            *addr = p;
            return s;
        }
        p = blend_view_ptr(s, "next", 0);
    }
    *addr = 0;
    return NoView();
}

static BlendView LinkedFrom(const Extractor *x, const ViewList *links, uint64_t sock) {
    for (size_t i = 0; i < links->len; i++) {
        BlendView l = links->items[i];
        if (blend_view_ptr(l, "tosock", 0) == sock) return blend_view_at_address(x->f, blend_view_ptr(l, "fromnode", 0), l.group, "bNode");
    }
    return NoView();
}

static void Scalar(const Extractor *x, BlendView shader, const char *ident, float *dst) {
    uint64_t sp = 0;
    BlendView s = Socket(x, shader, ident, &sp);
    BlendView val = blend_view_at_address(x->f, blend_view_ptr(s, "default_value", 0), s.group, "bNodeSocketValueFloat");
    if (blend_view_valid(val)) *dst = (float)blend_view_float(val, "value", (double)*dst, 0);
}

// Principled/Diffuse BSDF defaults and a directly linked image.
static bool ReadNodeMaterial(const Extractor *x, BlendView ma, BlendSceneMaterial *m) {
    BlendView tree = blend_view_deref(ma, "nodetree", 0);
    if (!blend_view_valid(tree)) return false;
    ViewList nodes = ARRAY_INIT, links = ARRAY_INIT;
    ListItems(blend_view_sub(tree, "nodes"), "bNode", &nodes);
    ListItems(blend_view_sub(tree, "links"), "bNodeLink", &links);

    BlendView shader = NoView();
    for (size_t i = 0; i < nodes.len; i++) {
        BlendView n = nodes.items[i];
        if (!StrFieldIs(n, "idname", "ShaderNodeOutputMaterial")) continue;
        uint64_t sp = 0;
        (void)Socket(x, n, "Surface", &sp);
        BlendView from = sp ? LinkedFrom(x, &links, sp) : NoView();
        if (blend_view_valid(from)) {
            shader = from;
            break;
        }
    }
    bool principled = blend_view_valid(shader) && StrFieldIs(shader, "idname", "ShaderNodeBsdfPrincipled");
    const bool diffuse = blend_view_valid(shader) && StrFieldIs(shader, "idname", "ShaderNodeBsdfDiffuse");
    if (!principled && !diffuse) {
        shader = NoView();
        for (size_t i = 0; i < nodes.len; i++) {
            if (StrFieldIs(nodes.items[i], "idname", "ShaderNodeBsdfPrincipled")) {
                shader = nodes.items[i];
                break;
            }
        }
        principled = blend_view_valid(shader);
    }
    bool ok = false;
    if (blend_view_valid(shader)) {
        uint64_t base_ptr = 0;
        BlendView base = Socket(x, shader, principled ? "Base Color" : "Color", &base_ptr);
        if (blend_view_valid(base)) {
            BlendView val = blend_view_at_address(x->f, blend_view_ptr(base, "default_value", 0), base.group, "bNodeSocketValueRGBA");
            for (size_t i = 0; blend_view_valid(val) && i < 4; i++) m->color[i] = (float)blend_view_float(val, "value", 1.0, i);
            BlendView from = LinkedFrom(x, &links, base_ptr);
            if (blend_view_valid(from) && StrFieldIs(from, "idname", "ShaderNodeTexImage"))
                ReadImage(x, blend_view_ptr(from, "id", 0), from.group, m);
        }
        Scalar(x, shader, "Roughness", &m->roughness);
        if (principled) {
            Scalar(x, shader, "Metallic", &m->metallic);
            float alpha = m->color[3];
            Scalar(x, shader, "Alpha", &alpha);
            m->color[3] = alpha;
        }
        ok = true;
    }
    array_free(&nodes);
    array_free(&links);
    return ok;
}

static void PushMaterial(BlendScene *s, BlendSceneMaterial m) {
    if (s->nmaterials == s->materials_cap) {
        s->materials_cap = s->materials_cap ? s->materials_cap * 2 : 8;
        s->materials = (BlendSceneMaterial *)xrealloc(s->materials, xmul(s->materials_cap, sizeof *s->materials));
    }
    s->materials[s->nmaterials++] = m;
}

static int MaterialIndex(Extractor *x, uint64_t ptr, size_t group) {
    const BlendFile *f = x->f;
    BlendView ma = blend_view_at_address(f, ptr, group, "Material");
    const uint64_t key = blend_view_valid(ma) ? ma.offset : ((uint64_t)1 << 63) | ptr;
    const int *known = (const int *)intmap_get(&x->materials, key);
    if (known) return *known;
    BlendSceneMaterial m;
    blend_scene_material_init(&m);
    if (blend_view_valid(ma)) {
        IdName(ma, &m.name);
        m.color[0] = (float)blend_view_float(ma, "r", 0.8, 0);
        m.color[1] = (float)blend_view_float(ma, "g", 0.8, 0);
        m.color[2] = (float)blend_view_float(ma, "b", 0.8, 0);
        m.color[3] = (float)(blend_view_has(ma, "a") ? blend_view_float(ma, "a", 1.0, 0) : blend_view_float(ma, "alpha", 1.0, 0));
        if (blend_view_has(ma, "roughness")) m.roughness = (float)blend_view_float(ma, "roughness", 0.5, 0);
        if (blend_view_has(ma, "metallic")) m.metallic = (float)blend_view_float(ma, "metallic", 0.0, 0);
        const bool nodes = f->version >= 500 || blend_view_int(ma, "use_nodes", 0, 0) != 0;
        const bool from_nodes = nodes && ReadNodeMaterial(x, ma, &m);
        if (!from_nodes) {
            // Blender Internal (<= 2.7x) image textures: the first
            // MTex mapped to colour whose Tex is an image.
            const BlendField *mtex = blend_struct_find(ma.type, SV_LIT("mtex"));
            for (size_t i = 0; mtex && i < mtex->count; i++) {
                BlendView mt = blend_view_deref(ma, "mtex", i);
                if (!blend_view_valid(mt) || !(blend_view_int(mt, "mapto", 0, 0) & 1)) continue;
                BlendView tex = blend_view_deref(mt, "tex", 0);
                if (blend_view_int(tex, "type", 0, 0) != 8) continue;  // TEX_IMAGE
                ReadImage(x, blend_view_ptr(tex, "ima", 0), tex.group, &m);
                break;
            }
        }
    } else {
        str_append_cstr(&m.name, "Material");
        Warn(x, SV_LIT("some materials are linked from other .blend libraries; using a default colour"));
    }
    const int idx = (int)x->out->nmaterials;
    PushMaterial(x->out, m);
    *(int *)intmap_put(&x->materials, key, NULL) = idx;
    return idx;
}

static uint64_t PointerInArray(const Extractor *x, uint64_t array_ptr, size_t group, size_t i) {
    size_t off = 0, avail = 0;
    if (!Range(x, array_ptr, group, &off, &avail)) return 0;
    const size_t ps = x->f->ptr_size;
    if ((i + 1) * ps > avail) return 0;
    return blend_read_pointer(x->f, off + i * ps);
}

// ---- objects ---------------------------------------------------------

// A corner's identity in an output part: its vertex, its face when flat
// shaded (UINT32_MAX for smooth corners), and its UV's bits.
typedef struct Key {
    uint32_t vert;
    uint32_t face;
    uint32_t u, v;
} Key;

static uint64_t KeyHash(const Key *k) {
    uint64_t h = k->vert * 0x9E3779B97F4A7C15ull;
    h ^= ((uint64_t)k->face + 0x632BE59BD9B4E019ull) * 0xBF58476D1CE4E5B9ull;
    h ^= ((uint64_t)k->u << 32 | k->v) * 0x94D049BB133111EBull;
    return h ^ (h >> 31);
}

typedef struct KeySlot {
    Key key;
    uint32_t index;
    bool used;
} KeySlot;

// One output part under construction, with its corner -> vertex map.
typedef struct Building {
    BlendScenePart part;
    KeySlot *slots;
    size_t cap, len;  // cap a power of two
} Building;

// The vertex index already given to `key`, or NULL after reserving a
// slot for it (the caller fills it).
static KeySlot *KeyFind(Building *bd, const Key *key, bool *inserted) {
    if ((bd->len + 1) * 2 > bd->cap) {
        const size_t old_cap = bd->cap;
        KeySlot *old = bd->slots;
        bd->cap = old_cap ? old_cap * 2 : 64;
        bd->slots = (KeySlot *)xcalloc(bd->cap, sizeof *bd->slots);
        for (size_t i = 0; i < old_cap; i++) {
            if (!old[i].used) continue;
            size_t at = (size_t)KeyHash(&old[i].key) & (bd->cap - 1);
            while (bd->slots[at].used) at = (at + 1) & (bd->cap - 1);
            bd->slots[at] = old[i];
        }
        free(old);
    }
    size_t at = (size_t)KeyHash(key) & (bd->cap - 1);
    while (bd->slots[at].used) {
        const Key *k = &bd->slots[at].key;
        if (k->vert == key->vert && k->face == key->face && k->u == key->u && k->v == key->v) {
            *inserted = false;
            return &bd->slots[at];
        }
        at = (at + 1) & (bd->cap - 1);
    }
    bd->slots[at].used = true;
    bd->slots[at].key = *key;
    bd->len++;
    *inserted = true;
    return &bd->slots[at];
}

typedef struct Emitter {
    const Geometry *g;
    const Mat4 *w;
    const Mat3 *nm;
    const double *fnorm, *vnorm;
    bool has_uv;
} Emitter;

static uint32_t Emit(const Emitter *e, Building *bd, uint32_t corner, uint32_t face) {
    const Geometry *g = e->g;
    const uint32_t v = g->corner_vert.items[corner];
    Key key = {v, g->face_smooth.items[face] ? UINT32_MAX : face, 0, 0};
    float u = 0, vv = 0;
    if (e->has_uv) {
        u = g->corner_uv.items[corner * 2];
        vv = g->corner_uv.items[corner * 2 + 1];
        memcpy(&key.u, &u, 4);
        memcpy(&key.v, &vv, 4);
    }
    bool inserted = false;
    KeySlot *slot = KeyFind(bd, &key, &inserted);
    if (!inserted) return slot->index;
    BlendScenePart *p = &bd->part;
    const uint32_t index = (uint32_t)(p->positions.len / 3);
    slot->index = index;
    const float *src = &g->pos.items[(uint32_t)(v * 3u)];
    double world[3];
    for (size_t r = 0; r < 3; r++) {
        world[r] = e->w->m[0][r] * (double)src[0] + e->w->m[1][r] * (double)src[1] + e->w->m[2][r] * (double)src[2] + e->w->m[3][r];
    }
    const double *n = g->face_smooth.items[face] ? &e->vnorm[(uint32_t)(v * 3u)] : &e->fnorm[(uint32_t)(face * 3u)];
    double wn[3];
    for (size_t r = 0; r < 3; r++) wn[r] = e->nm->m[0][r] * n[0] + e->nm->m[1][r] * n[1] + e->nm->m[2][r] * n[2];
    const double len = sqrt(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
    if (len > 1e-20) {
        for (size_t r = 0; r < 3; r++) wn[r] /= len;
    } else {
        wn[0] = 0;
        wn[1] = 0;
        wn[2] = 1;
    }
    // Z-up -> Y-up: (x, y, z) -> (x, z, -y).
    array_push(&p->positions, (float)world[0]);
    array_push(&p->positions, (float)world[2]);
    array_push(&p->positions, (float)-world[1]);
    array_push(&p->normals, (float)wn[0]);
    array_push(&p->normals, (float)wn[2]);
    array_push(&p->normals, (float)-wn[1]);
    if (e->has_uv) {
        array_push(&p->texcoords, u);
        array_push(&p->texcoords, 1.0f - vv);
    }
    return index;
}

static void PushPart(BlendScene *s, BlendScenePart p) {
    if (s->nparts == s->parts_cap) {
        s->parts_cap = s->parts_cap ? s->parts_cap * 2 : 8;
        s->parts = (BlendScenePart *)xrealloc(s->parts, xmul(s->parts_cap, sizeof *s->parts));
    }
    s->parts[s->nparts++] = p;
}

static void PartFree(BlendScenePart *p) {
    str_free(&p->name);
    array_free(&p->positions);
    array_free(&p->normals);
    array_free(&p->texcoords);
    array_free(&p->indices);
}

static void ExtractObject(Extractor *x, BlendView ob) {
    const BlendFile *f = x->f;
    Str name = STR_INIT;
    IdName(ob, &name);
    BlendView me = NoView();
    if (blend_view_ptr(blend_view_sub(ob, "id"), "lib", 0) != 0) {
        WarnObject(x, &name, " is linked from another .blend library and was skipped");
        goto done;
    }
    if (blend_view_int(ob, "type", 0, 0) != 1) goto done;  // OB_MESH
    me = blend_view_at_address(f, blend_view_ptr(ob, "data", 0), ob.group, "Mesh");
    if (!blend_view_valid(me)) goto done;
    if (blend_view_ptr(blend_view_sub(me, "id"), "lib", 0) != 0) {
        WarnObject(x, &name, " uses a mesh linked from another .blend library and was skipped");
        goto done;
    }

    {
        ViewList mods = ARRAY_INIT;
        ListItems(blend_view_sub(ob, "modifiers"), "ModifierData", &mods);
        if (mods.len > 0) {
            Str w = STR_INIT;
            str_append_cstr(&w, ": modifiers not applied (");
            for (size_t i = 0; i < mods.len; i++) {
                if (i > 0) str_append_cstr(&w, ", ");
                blend_view_str(mods.items[i], "name", &w);
            }
            str_push(&w, ')');
            WarnObject(x, &name, str_cstr(&w));
            str_free(&w);
        }
        array_free(&mods);
    }

    Geometry **cached = (Geometry **)intmap_get(&x->geometry_cache, me.offset);
    const Geometry *g;
    if (cached) {
        g = *cached;
    } else {
        Geometry *made = (Geometry *)xmalloc(sizeof *made);
        *made = ReadGeometry(x, me, &name);
        *(Geometry **)intmap_put(&x->geometry_cache, me.offset, NULL) = made;
        g = made;
    }
    if (!g->ok || Faces(g) == 0) goto done;

    {
        // Material slots: object-linked slots override the mesh's.
        int64_t slots64 = 1;
        const int64_t me_totcol = blend_view_int(me, "totcol", 0, 0), ob_totcol = blend_view_int(ob, "totcol", 0, 0);
        if (slots64 < me_totcol) slots64 = me_totcol;
        if (slots64 < ob_totcol) slots64 = ob_totcol;
        const size_t slots = (size_t)slots64;
        int *slot_material = (int *)xmalloc(xmul(slots, sizeof(int)));
        for (size_t s = 0; s < slots; s++) slot_material[s] = -1;
        const uint64_t matbits_ptr = blend_view_ptr(ob, "matbits", 0);
        size_t mb_off = 0, mb_avail = 0;
        const bool have_matbits = matbits_ptr && Range(x, matbits_ptr, ob.group, &mb_off, &mb_avail);
        const int64_t colbits = blend_view_int(ob, "colbits", 0, 0);
        for (size_t s = 0; s < slots; s++) {
            const bool object_linked = have_matbits ? (s < mb_avail && f->bytes.ptr[mb_off + s] != 0)
                                                    : (!blend_view_has(ob, "matbits") && s < 32 && ((colbits >> s) & 1));
            const uint64_t from_ob = PointerInArray(x, blend_view_ptr(ob, "mat", 0), ob.group, s);
            const uint64_t from_me = PointerInArray(x, blend_view_ptr(me, "mat", 0), me.group, s);
            if (object_linked && from_ob) {
                slot_material[s] = MaterialIndex(x, from_ob, ob.group);
            } else if (from_me) {
                slot_material[s] = MaterialIndex(x, from_me, me.group);
            } else if (from_ob) {
                slot_material[s] = MaterialIndex(x, from_ob, ob.group);
            }
        }

        const Mat4 w = World(x, ob, 0);
        const Mat3 nm = NormalMatrix(&w);
        const bool flip = Det3(&w) < 0.0;

        const size_t nv = g->pos.len / 3;
        const size_t nf = Faces(g);
        // Face normals (Newell's method) and area-weighted vertex normals.
        double *fnorm = (double *)xcalloc(nf * 3 + 1, sizeof(double));
        double *vnorm = (double *)xcalloc(nv * 3 + 1, sizeof(double));
        for (size_t fi = 0; fi < nf; fi++) {
            double n[3] = {0, 0, 0};
            const uint32_t s = g->face_start.items[fi], e = g->face_start.items[fi + 1];
            for (uint32_t c = s; c < e; c++) {
                const float *a = &g->pos.items[(uint32_t)(g->corner_vert.items[c] * 3u)];
                const float *b = &g->pos.items[(uint32_t)(g->corner_vert.items[c + 1 < e ? c + 1 : s] * 3u)];
                n[0] += (double)((a[1] - b[1]) * (a[2] + b[2]));
                n[1] += (double)((a[2] - b[2]) * (a[0] + b[0]));
                n[2] += (double)((a[0] - b[0]) * (a[1] + b[1]));
            }
            for (size_t k = 0; k < 3; k++) fnorm[fi * 3 + k] = n[k];
            for (uint32_t c = s; c < e; c++) {
                for (size_t k = 0; k < 3; k++) vnorm[(uint32_t)(g->corner_vert.items[c] * 3u) + k] += n[k];
            }
        }

        Building **parts = (Building **)xcalloc(slots, sizeof(Building *));
        size_t nparts = 0;
        const Emitter em = {g, &w, &nm, fnorm, vnorm, g->corner_uv.len != 0};
        for (size_t fi = 0; fi < nf; fi++) {
            const uint32_t s = g->face_start.items[fi], e = g->face_start.items[fi + 1];
            if (e - s < 3) continue;
            const size_t slot = (size_t)ClampInt(g->face_mat.items[fi], 0, (int)slots - 1);
            if (!parts[slot]) {
                parts[slot] = (Building *)xcalloc(1, sizeof(Building));
                parts[slot]->part.material = -1;
                nparts++;
            }
            Building *bd = parts[slot];
            const uint32_t face = (uint32_t)fi;
            const uint32_t a = Emit(&em, bd, s, face);
            for (uint32_t c = s + 1; c + 1 < e; c++) {
                const uint32_t b = Emit(&em, bd, c, face);
                const uint32_t d = Emit(&em, bd, c + 1, face);
                array_push(&bd->part.indices, a);
                array_push(&bd->part.indices, flip ? d : b);
                array_push(&bd->part.indices, flip ? b : d);
            }
        }
        for (size_t slot = 0; slot < slots; slot++) {
            Building *bd = parts[slot];
            if (!bd) continue;
            BlendScenePart *p = &bd->part;
            if (p->indices.len == 0) {
                PartFree(p);
            } else {
                p->material = slot_material[slot];
                str_append(&p->name, str_view(&name));
                if (nparts > 1) {
                    str_push(&p->name, '.');
                    if (p->material >= 0) str_append(&p->name, str_view(&x->out->materials[(size_t)p->material].name));
                    else str_appendf(&p->name, "%zu", slot);
                }
                PushPart(x->out, *p);
            }
            free(bd->slots);
            free(bd);
        }
        free(parts);
        free(fnorm);
        free(vnorm);
        free(slot_material);
    }
done:
    str_free(&name);
}

static bool Run(Extractor *x, Str *error) {
    const BlendFile *f = x->f;
    x->out->version = f->version;
    str_set(&x->out->compression, sv_from_cstr(f->compression));
    const BlendStruct *object = blend_file_find_struct(f, SV_LIT("Object"));
    if (!object || !blend_file_find_struct(f, SV_LIT("Mesh"))) {
        if (error) str_set(error, SV_LIT(".blend file has no Object/Mesh types in its SDNA"));
        return false;
    }
    for (size_t i = 0; i < f->nblocks; i++) {
        const BlendBlock *b = &f->blocks[i];
        if (!blend_block_is(b, "OB")) continue;
        BlendView ob = blend_view(f, object, b->offset, b->group);
        if (b->len < object->size) continue;
        ExtractObject(x, ob);
    }
    if (x->out->nparts == 0) {
        if (error) {
            str_set(error, SV_LIT("no mesh geometry found in .blend file"));
            if (x->out->warnings.len > 0) {
                str_append_cstr(error, " (");
                str_append(error, str_view(&x->out->warnings.items[0]));
                str_append_cstr(error, ")");
            }
        }
        return false;
    }
    return true;
}

void blend_scene_material_init(BlendSceneMaterial *m) {
    memset(m, 0, sizeof *m);
    m->color[0] = m->color[1] = m->color[2] = 0.8f;
    m->color[3] = 1.0f;
    m->roughness = 0.5f;
}

void blend_scene_init(BlendScene *s) { memset(s, 0, sizeof *s); }

void blend_scene_free(BlendScene *s) {
    str_free(&s->compression);
    for (size_t i = 0; i < s->nparts; i++) PartFree(&s->parts[i]);
    free(s->parts);
    for (size_t i = 0; i < s->nmaterials; i++) {
        BlendSceneMaterial *m = &s->materials[i];
        str_free(&m->name);
        str_free(&m->image_name);
        str_free(&m->image_path);
        array_free(&m->image_packed);
    }
    free(s->materials);
    strlist_free(&s->warnings);
    memset(s, 0, sizeof *s);
}

bool blend_read_scene_from_bytes(StrView bytes, StrView base_dir, BlendScene *out, Str *error) {
    BlendFile f;
    blend_file_init(&f);
    bool ok = false;
    if (blend_file_parse(&f, bytes, error)) {
        Extractor x;
        memset(&x, 0, sizeof x);
        x.f = &f;
        x.base_dir = base_dir;
        x.out = out;
        intmap_init(&x.materials, sizeof(int));
        intmap_init(&x.world_cache, sizeof(Mat4));
        intmap_init(&x.geometry_cache, sizeof(Geometry *));
        ok = Run(&x, error);
        for (size_t i = 0; i < intmap_len(&x.geometry_cache); i++) {
            Geometry *g = *(Geometry **)intmap_value_at(&x.geometry_cache, i);
            GeometryFree(g);
            free(g);
        }
        intmap_free(&x.materials);
        intmap_free(&x.world_cache);
        intmap_free(&x.geometry_cache);
    }
    blend_file_free(&f);
    return ok;
}

bool blend_read_scene(const char *path, BlendScene *out, Str *error) {
    FILE *in = fopen(path, "rb");
    if (!in) {
        if (error) {
            str_clear(error);
            str_appendf(error, "cannot open %s", path);
        }
        return false;
    }
    // (A directory opens and reads as empty, as std::ifstream had it.)
    Str bytes = STR_INIT;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) str_append_n(&bytes, buf, n);
    fclose(in);
    const StrView p = sv_from_cstr(path);
    const size_t slash = sv_rfind_char(p, '/');
    const StrView dir = slash == SV_NPOS ? SV_LIT(".") : sv_make(p.ptr, slash);
    const bool ok = blend_read_scene_from_bytes(str_view(&bytes), dir, out, error);
    str_free(&bytes);
    return ok;
}
