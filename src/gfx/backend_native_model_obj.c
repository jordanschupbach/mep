// Wavefront OBJ importer for Stage B8. Hand-written (no vendored parser
// needed -- OBJ is a simple, well-documented text format): parses v/vt/
// vn/f records, fan-triangulates polygons with more than 3 corners, and
// flattens OBJ's independently-indexed v/vt/vn face corners into one
// flat per-corner vertex array (no deduplication -- simpler and correct;
// a memory/performance optimization for later if large OBJ imports ever
// need it).
//
// Material scope: one material for the whole imported mesh (matching
// this importer's own "single flat mesh, no per-material split" scope --
// a multi-material OBJ would need per-material mesh splitting to look
// right, which is out of scope here same as it always was). Resolves
// mtllib's referenced .mtl file and takes whichever material the first
// `usemtl` line names (or the .mtl's first `newmtl` block if the OBJ
// never names one), reading just Kd (diffuse/base color) and map_Kd
// (diffuse/base color texture) -- matching model3d_doc.h's own
// Object3D::color/texture_index scope (flat tint + one texture, no
// normal/metallic-roughness/emissive maps).
//
// Lines are tokenized exactly the way the C++ original's
// std::istringstream did (see ObjLineStream below), so that malformed
// lines import the same as they always did.

#include "gfx/model_loaders.h"

#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/str.h"
#include "gfx/model_read_util.h"
#include "gfx/renderer2d.h"
#include "gfx/renderer3d.h"
#include "gfx/vecmath.h"
#include "image_codec.h"

typedef struct ObjV3 {
    float x, y, z;
} ObjV3;
typedef struct ObjV2 {
    float x, y;
} ObjV2;
typedef struct ObjFaceVertex {
    int vi, ti, ni;  // 1-based OBJ indices, 0 = absent
} ObjFaceVertex;

typedef ARRAY(ObjV3) ObjV3Array;
typedef ARRAY(ObjV2) ObjV2Array;
typedef ARRAY(ObjFaceVertex) ObjFaceVertexArray;

// ---- line tokenizing ------------------------------------------------------
//
// One line read the way `std::istringstream iss(line)` with `>>` into a
// std::string or a float read it under libstdc++: each extraction skips
// leading whitespace (the "C" locale's six space characters); once one
// fails -- or one runs into the end of the line -- every later extraction
// on the line leaves its target untouched. A float extraction consumes
// the longest prefix shaped like a number (sign, digits, one '.', one
// exponent) and converts it with strtof; if that prefix isn't a complete
// number ("", "-", ".", "1e") the target becomes 0, and an overflow
// becomes +-FLT_MAX, both failing the stream. So "1.5abc" reads 1.5 and
// leaves "abc" to fail the next float.

typedef struct ObjLineStream {
    StrView line;
    size_t pos;
    bool fail;
    bool eof;
} ObjLineStream;

static ObjLineStream obj_line_stream(StrView line) {
    ObjLineStream s = {line, 0, false, false};
    return s;
}

static bool obj_is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

// istream::sentry: false (and failed) unless something is left to read.
static bool obj_sentry(ObjLineStream *s) {
    if (s->fail || s->eof) {
        s->fail = true;
        return false;
    }
    while (s->pos < s->line.len && obj_is_space(s->line.ptr[s->pos])) s->pos++;
    if (s->pos == s->line.len) {
        s->eof = true;
        s->fail = true;
        return false;
    }
    return true;
}

// `>> std::string`: the next whitespace-delimited word (NUL bytes included).
static bool obj_read_word(ObjLineStream *s, Str *out) {
    if (!obj_sentry(s)) return false;
    size_t start = s->pos;
    while (s->pos < s->line.len && !obj_is_space(s->line.ptr[s->pos])) s->pos++;
    if (s->pos == s->line.len) s->eof = true;
    str_set(out, sv_make(s->line.ptr + start, s->pos - start));
    return true;
}

// `>> float` (libstdc++'s num_get::_M_extract_float in the "C" locale,
// then its strtof-based conversion). mep never calls setlocale, so strtof
// reads '.' as the decimal point here just as the "C" locale did there.
static void obj_read_float(ObjLineStream *s, float *v) {
    if (!obj_sentry(s)) return;
    const char *p = s->line.ptr;
    const size_t n = s->line.len;
    size_t i = s->pos;
    char c = p[i];
    bool at_end = false;
    Str x = STR_INIT;

    if (c == '+' || c == '-') {
        str_push(&x, c);
        if (++i < n) c = p[i];
        else at_end = true;
    }
    // Leading zeros collapse to one.
    bool found_mantissa = false;
    while (!at_end && c == '0') {
        if (!found_mantissa) {
            str_push(&x, '0');
            found_mantissa = true;
        }
        if (++i < n) c = p[i];
        else at_end = true;
    }
    bool found_dec = false, found_sci = false;
    while (!at_end) {
        if (c >= '0' && c <= '9') {
            str_push(&x, c);
            found_mantissa = true;
        } else if (c == '.' && !found_dec && !found_sci) {
            str_push(&x, '.');
            found_dec = true;
        } else if ((c == 'e' || c == 'E') && !found_sci && found_mantissa) {
            str_push(&x, 'e');
            found_sci = true;
            if (++i < n) {
                c = p[i];
                if (c == '+' || c == '-') str_push(&x, c);
                else continue;
            } else {
                at_end = true;
                break;
            }
        } else {
            break;
        }
        if (++i < n) c = p[i];
        else at_end = true;
    }
    s->pos = i;
    if (at_end) s->eof = true;

    const char *text = str_cstr(&x);
    char *end = NULL;
    float f = strtof(text, &end);
    if (end == text || *end != '\0') {
        f = 0.0f;
        s->fail = true;
    } else if (f == INFINITY) {
        f = FLT_MAX;
        s->fail = true;
    } else if (f == -INFINITY) {
        f = -FLT_MAX;
        s->fail = true;
    }
    *v = f;
    str_free(&x);
}

// std::getline over a whole file: the next '\n'-terminated line (without
// the '\n'); a final line with no '\n' still counts, an empty tail doesn't.
static bool obj_next_line(StrView text, size_t *pos, StrView *line) {
    if (*pos >= text.len) return false;
    size_t nl = sv_find_char(text, '\n', *pos);
    size_t end = nl == SV_NPOS ? text.len : nl;
    *line = sv_make(text.ptr + *pos, end - *pos);
    *pos = nl == SV_NPOS ? text.len : nl + 1;
    // CRLF files: drop the '\r' too.
    if (line->len > 0 && line->ptr[line->len - 1] == '\r') line->len--;
    return true;
}

// std::atoi of a token piece (which, like the std::string the C++ passed
// through c_str(), ends at its first NUL byte anyway).
static int obj_atoi(StrView v, Str *scratch) {
    str_set(scratch, v);
    return atoi(str_cstr(scratch));
}

// Parses one face-corner token: "v", "v/t", "v//n", or "v/t/n". Negative
// (relative-to-end) indices are resolved by the caller, which knows the
// current v/vt/vn counts.
static ObjFaceVertex obj_parse_face_token(StrView tok, Str *scratch) {
    ObjFaceVertex fv = {0, 0, 0};
    size_t p1 = sv_find_char(tok, '/', 0);
    fv.vi = obj_atoi(sv_sub(tok, 0, p1), scratch);
    if (p1 != SV_NPOS) {
        size_t p2 = sv_find_char(tok, '/', p1 + 1);
        StrView ts = p2 != SV_NPOS ? sv_sub(tok, p1 + 1, p2 - p1 - 1) : sv_tail(tok, p1 + 1);
        if (ts.len > 0) fv.ti = obj_atoi(ts, scratch);
        if (p2 != SV_NPOS) {
            StrView ns = sv_tail(tok, p2 + 1);
            if (ns.len > 0) fv.ni = obj_atoi(ns, scratch);
        }
    }
    return fv;
}

// Directory part of `path` (up to and including its last slash).
static StrView obj_dir_of(StrView path) { return sv_make(path.ptr, model_dir_len(path.ptr, path.len)); }

// Decodes an image file via image_codec and uploads it as a GPU texture
// -- same "decode then upload, caller reads it back with
// gfx_load_image_from_texture later" dance model3d_doc.cpp's own
// texture-import path already does, so a material's texture here behaves
// identically once LoadModel returns.
static GfxTexture2D obj_load_texture_from_file(const char *path) {
    GfxTexture2D none = {0, 0, 0, 1, 0};
    int w = 0, h = 0;
    Str error = STR_INIT;
    unsigned char *pixels = image_codec_decode_file(path, &w, &h, &error);
    if (pixels == NULL) {
        fprintf(stderr, "gfx native: OBJ import: couldn't decode texture '%s': %s\n", path, str_cstr(&error));
        str_free(&error);
        return none;
    }
    str_free(&error);
    GfxImage img = {pixels, w, h, 1, GFX_PIXEL_FORMAT_R8G8B8A8};
    GfxTexture2D tex = gfx_load_texture_from_image(img);
    free(pixels);
    return tex;
}

static unsigned char obj_unit_to_byte(float v) {
    // std::clamp(v, 0.0f, 1.0f) * 255.0f
    float c = v < 0.0f ? 0.0f : (1.0f < v ? 1.0f : v);
    return (unsigned char)(c * 255.0f);
}

// Reads Kd/map_Kd from the given .mtl file's `target_name` newmtl block
// (or its first block, if target_name is empty -- no usemtl line seen).
// Returns a default-white, textureless material if the file, block, or
// properties aren't found -- same fallback raylib's own OBJ loader uses.
// `mtl_path` may hold a NUL byte (it came from an OBJ token); the file
// opened is the part before it, as with the C++ std::ifstream.
static GfxMaterial obj_load_material_from_mtl(StrView mtl_path, StrView target_name) {
    GfxMaterial mat;
    memset(&mat, 0, sizeof mat);
    GfxMaterialMap *maps = gfx_material_maps_new(GFX_MAX_MATERIAL_MAPS);
    GfxColor white = GFX_WHITE_INIT;
    maps[GFX_MATERIAL_MAP_ALBEDO].color = white;
    // OBJ/MTL has no PBR roughness/metallic concept of its own (Phong-era
    // Ns/Ks, not a natural roughness/metallic mapping) -- same plausible
    // semi-matte default as LoadMaterialDefault's own (backend_native_
    // renderer3d.cpp), not GfxMaterialMap::value's mirror-smooth 0.0f
    // default, since nothing below this ever sets it for OBJ.
    maps[GFX_MATERIAL_MAP_ROUGHNESS].value = 0.5f;
    mat.maps = maps;

    Str path = str_from(mtl_path);
    Str text = STR_INIT;
    if (!model_read_file(str_cstr(&path), &text)) {
        str_free(&path);
        return mat;
    }
    StrView mtl_dir = obj_dir_of(mtl_path);

    Str current_name = STR_INIT, tag = STR_INIT, tex_path = STR_INIT;
    bool in_target_block = target_name.len == 0;  // no usemtl -- take the first block
    bool matched_any_block = false;
    size_t pos = 0;
    StrView line;
    while (obj_next_line(str_view(&text), &pos, &line)) {
        ObjLineStream iss = obj_line_stream(line);
        str_clear(&tag);
        obj_read_word(&iss, &tag);
        if (sv_eq_cstr(str_view(&tag), "newmtl")) {
            obj_read_word(&iss, &current_name);
            in_target_block =
                target_name.len == 0 ? !matched_any_block : sv_eq(str_view(&current_name), target_name);
            if (in_target_block) matched_any_block = true;
        } else if (sv_eq_cstr(str_view(&tag), "Kd") && in_target_block) {
            float r = 1, g = 1, b = 1;
            obj_read_float(&iss, &r);
            obj_read_float(&iss, &g);
            obj_read_float(&iss, &b);
            GfxColor kd = {obj_unit_to_byte(r), obj_unit_to_byte(g), obj_unit_to_byte(b), 255};
            maps[GFX_MATERIAL_MAP_ALBEDO].color = kd;
        } else if (sv_eq_cstr(str_view(&tag), "map_Kd") && in_target_block) {
            str_clear(&tex_path);
            obj_read_word(&iss, &tex_path);
            if (tex_path.len > 0) {
                Str full = str_from(mtl_dir);
                str_append(&full, str_view(&tex_path));
                maps[GFX_MATERIAL_MAP_ALBEDO].texture = obj_load_texture_from_file(str_cstr(&full));
                str_free(&full);
            }
        }
    }
    str_free(&current_name);
    str_free(&tag);
    str_free(&tex_path);
    str_free(&text);
    str_free(&path);
    return mat;
}

GfxModel gfx_load_obj_model(const char *path) {
    GfxModel model;
    memset(&model, 0, sizeof model);
    Str text = STR_INIT;
    if (!model_read_file(path, &text)) {
        fprintf(stderr, "gfx native: OBJ import: couldn't open '%s'\n", path);
        return model;
    }

    ObjV3Array positions = ARRAY_INIT, normals = ARRAY_INIT;
    ObjV2Array texcoords = ARRAY_INIT;
    ObjFaceVertexArray face_verts = ARRAY_INIT;  // flattened, already fan-triangulated
    ObjFaceVertexArray poly = ARRAY_INIT;
    Str mtllib_name = STR_INIT, first_usemtl = STR_INIT;
    Str tag = STR_INIT, tok = STR_INIT, scratch = STR_INIT;

    size_t pos = 0;
    StrView line;
    while (obj_next_line(str_view(&text), &pos, &line)) {
        if (line.len == 0 || line.ptr[0] == '#') continue;
        ObjLineStream iss = obj_line_stream(line);
        str_clear(&tag);
        obj_read_word(&iss, &tag);
        StrView t = str_view(&tag);
        if (sv_eq_cstr(t, "v")) {
            ObjV3 p = {0, 0, 0};
            obj_read_float(&iss, &p.x);
            obj_read_float(&iss, &p.y);
            obj_read_float(&iss, &p.z);
            array_push(&positions, p);
        } else if (sv_eq_cstr(t, "vt")) {
            ObjV2 tc = {0, 0};
            obj_read_float(&iss, &tc.x);
            obj_read_float(&iss, &tc.y);
            array_push(&texcoords, tc);
        } else if (sv_eq_cstr(t, "vn")) {
            ObjV3 nv = {0, 0, 0};
            obj_read_float(&iss, &nv.x);
            obj_read_float(&iss, &nv.y);
            obj_read_float(&iss, &nv.z);
            array_push(&normals, nv);
        } else if (sv_eq_cstr(t, "f")) {
            array_clear(&poly);
            while (obj_read_word(&iss, &tok)) {
                ObjFaceVertex fv = obj_parse_face_token(str_view(&tok), &scratch);
                if (fv.vi < 0) fv.vi = (int)positions.len + fv.vi + 1;
                if (fv.ti < 0) fv.ti = (int)texcoords.len + fv.ti + 1;
                if (fv.ni < 0) fv.ni = (int)normals.len + fv.ni + 1;
                array_push(&poly, fv);
            }
            // Fan triangulation: correct for the convex polygons OBJ
            // exporters produce in practice, same assumption raylib's
            // own OBJ loader (via tinyobj_loader) makes.
            for (size_t i = 1; i + 1 < poly.len; i++) {
                array_push(&face_verts, poly.items[0]);
                array_push(&face_verts, poly.items[i]);
                array_push(&face_verts, poly.items[i + 1]);
            }
        } else if (sv_eq_cstr(t, "mtllib") && mtllib_name.len == 0) {
            obj_read_word(&iss, &mtllib_name);
        } else if (sv_eq_cstr(t, "usemtl") && first_usemtl.len == 0) {
            obj_read_word(&iss, &first_usemtl);
        }
        // o/g/s: skipped, no effect on this importer's single-mesh output.
    }
    str_free(&text);
    str_free(&tag);
    str_free(&tok);
    str_free(&scratch);
    array_free(&poly);

    if (face_verts.len == 0) {
        fprintf(stderr, "gfx native: OBJ import: '%s' has no faces\n", path);
        array_free(&positions);
        array_free(&normals);
        array_free(&texcoords);
        array_free(&face_verts);
        str_free(&mtllib_name);
        str_free(&first_usemtl);
        return model;
    }

    int vcount = (int)face_verts.len;
    float *verts = (float *)xmalloc(xmul((size_t)vcount * 3, sizeof(float)));
    float *uvs = (float *)xmalloc(xmul((size_t)vcount * 2, sizeof(float)));
    float *norms = (float *)xmalloc(xmul((size_t)vcount * 3, sizeof(float)));
    bool has_normals = normals.len > 0;
    for (size_t i = 0; i < (size_t)vcount; i++) {
        const ObjFaceVertex fv = face_verts.items[i];
        ObjV3 p = {0, 0, 0};
        if (fv.vi >= 1 && fv.vi <= (int)positions.len) p = positions.items[fv.vi - 1];
        verts[i * 3 + 0] = p.x;
        verts[i * 3 + 1] = p.y;
        verts[i * 3 + 2] = p.z;
        ObjV2 tc = {0, 0};
        if (fv.ti >= 1 && fv.ti <= (int)texcoords.len) tc = texcoords.items[fv.ti - 1];
        uvs[i * 2 + 0] = tc.x;
        uvs[i * 2 + 1] = tc.y;
        ObjV3 nv = {0, 1, 0};
        if (has_normals && fv.ni >= 1 && fv.ni <= (int)normals.len) nv = normals.items[fv.ni - 1];
        norms[i * 3 + 0] = nv.x;
        norms[i * 3 + 1] = nv.y;
        norms[i * 3 + 2] = nv.z;
    }
    array_free(&positions);
    array_free(&normals);
    array_free(&texcoords);
    array_free(&face_verts);

    GfxMesh *meshes = gfx_meshes_new(1);
    meshes[0].vertexCount = vcount;
    meshes[0].triangleCount = vcount / 3;
    meshes[0].vertices = verts;
    meshes[0].texcoords = uvs;
    meshes[0].normals = norms;
    // No index buffer: face_verts is already flat per-corner data (see
    // this file's own top comment on skipping deduplication), so this
    // mesh draws via glDrawArrays, not glDrawElements -- UploadMesh/
    // DrawMesh already handle a null mesh.indices this way.

    GfxMaterial *materials = gfx_materials_new(1);
    if (mtllib_name.len == 0) {
        materials[0] = gfx_load_material_default();
    } else {
        StrView p = sv_from_cstr(path);
        Str mtl_path = str_from(obj_dir_of(p));
        str_append(&mtl_path, str_view(&mtllib_name));
        materials[0] = obj_load_material_from_mtl(str_view(&mtl_path), str_view(&first_usemtl));
        str_free(&mtl_path);
    }
    str_free(&mtllib_name);
    str_free(&first_usemtl);
    int *mesh_material = (int *)xcalloc(1, sizeof(int));

    model.transform = gfx_matrix_identity();
    model.meshCount = 1;
    model.meshes = meshes;
    model.materialCount = 1;
    model.materials = materials;
    model.meshMaterial = mesh_material;
    return model;
}
