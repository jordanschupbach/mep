// Blender (.blend) import for the 3D modeler. See model3d_blend_import.h.

#include "model3d_blend_import.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/thread.h"
#include "blend_scene.h"
#include "embed/python/blender_export.py.h"
#include "image_codec.h"

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
#define MEP_BLEND_IMPORT_POSIX 1
#include <sys/wait.h>
#include <unistd.h>
#endif

bool model3d_is_blend_path(StrView path) {
    size_t dot = path.len;
    for (size_t i = path.len; i-- > 0;)
        if (path.ptr[i] == '.') {
            dot = i;
            break;
        }
    if (dot == path.len || path.len - dot - 1 != 5) return false;
    static const char kBlend[] = "blend";
    for (size_t i = 0; i < 5; i++)
        if (tolower((unsigned char)path.ptr[dot + 1 + i]) != kBlend[i]) return false;
    return true;
}

static AtomicInt g_blend_importer;  // a Model3DBlendImporter; zero is BUILTIN

void model3d_set_blend_importer(Model3DBlendImporter mode) { atomic_int_store(&g_blend_importer, (int64_t)mode); }
Model3DBlendImporter model3d_blend_importer(void) { return (Model3DBlendImporter)atomic_int_load(&g_blend_importer); }

bool model3d_parse_blend_importer(StrView name, Model3DBlendImporter *out) {
    if (name.len == 0 || sv_eq_cstr(name, "builtin")) *out = MODEL3D_BLEND_BUILTIN;
    else if (sv_eq_cstr(name, "auto")) *out = MODEL3D_BLEND_AUTO;
    else if (sv_eq_cstr(name, "blender")) *out = MODEL3D_BLEND_BLENDER;
    else return false;
    return true;
}

const char *model3d_blend_importer_name(Model3DBlendImporter mode) {
    switch (mode) {
        case MODEL3D_BLEND_BUILTIN:
            return "builtin";
        case MODEL3D_BLEND_AUTO:
            return "auto";
        case MODEL3D_BLEND_BLENDER:
            return "blender";
    }
    return "builtin";
}

// A material's base-colour image (packed bytes, else its file) as a new
// scene texture; -1 when there is none or it cannot be decoded (the object
// then just shows its flat colour).
static int import_blend_image(const BlendSceneMaterial *m, Model3DScene *scene, StrList *warnings) {
    if (m->image_packed.len == 0 && m->image_path.len == 0) return -1;
    int w = 0, h = 0;
    Str error = STR_INIT;
    unsigned char *pixels = NULL;
    if (m->image_packed.len) pixels = image_codec_decode(m->image_packed.items, m->image_packed.len, &w, &h, &error);
    if (!pixels && m->image_path.len) {
        str_clear(&error);
        pixels = image_codec_decode_file(str_cstr(&m->image_path), &w, &h, &error);
    }
    if (!pixels) {
        if (warnings) {
            Str msg = str_from_cstr("material ");
            str_append(&msg, str_view(&m->name));
            str_append(&msg, SV_LIT(": texture "));
            str_append(&msg, str_view(m->image_path.len == 0 ? &m->image_name : &m->image_path));
            str_append(&msg, SV_LIT(" not loaded ("));
            str_append(&msg, str_view(&error));
            str_push(&msg, ')');
            strlist_push(warnings, str_view(&msg));
            str_free(&msg);
        }
        str_free(&error);
        return -1;
    }
    str_free(&error);
    Model3DTexture td;
    model3d_texture_init(&td);
    if (m->image_name.len == 0) {
        str_set(&td.name, str_view(&m->name));
        str_append(&td.name, SV_LIT("_tex"));
    } else {
        str_set(&td.name, str_view(&m->image_name));
    }
    td.width = w;
    td.height = h;
    const size_t bytes = (size_t)w * (size_t)h * 4;
    array_resize(&td.pixels, bytes);
    if (bytes) memcpy(td.pixels.items, pixels, bytes);
    free(pixels);
    const int index = (int)scene->textures.len;
    array_push(&scene->textures, td);
    return index;
}

// Takes `src` (same layout), leaving it empty.
#define TAKE_ARRAY(dst, src)          \
    do {                              \
        (dst).items = (src).items;    \
        (dst).len = (src).len;        \
        (dst).cap = (src).cap;        \
        (src).items = NULL;           \
        (src).len = (src).cap = 0;    \
    } while (0)

bool model3d_load_blend(StrView blend_path, Model3DScene *out, Str *error, StrList *warnings) {
    BlendScene bs;
    blend_scene_init(&bs);
    Str path = str_from(blend_path);
    const bool read = blend_read_scene(str_cstr(&path), &bs, error);
    str_free(&path);
    if (!read) {
        blend_scene_free(&bs);
        return false;
    }
    if (warnings) {
        strlist_free(warnings);
        for (size_t i = 0; i < bs.warnings.len; i++) strlist_push(warnings, str_view(&bs.warnings.items[i]));
    }
    // Each material's texture, imported once (-2 = not yet).
    int *material_texture = (int *)malloc((bs.nmaterials ? bs.nmaterials : 1) * sizeof *material_texture);
    if (!material_texture) abort();
    for (size_t i = 0; i < bs.nmaterials; i++) material_texture[i] = -2;
    for (size_t pi = 0; pi < bs.nparts; pi++) {
        BlendScenePart *part = &bs.parts[pi];
        Model3DMesh md;
        model3d_mesh_init(&md);
        str_set(&md.name, str_view(&part->name));
        TAKE_ARRAY(md.positions, part->positions);
        TAKE_ARRAY(md.normals, part->normals);
        TAKE_ARRAY(md.texcoords, part->texcoords);
        TAKE_ARRAY(md.indices, part->indices);
        const int mesh_index = (int)out->meshes.len;
        array_push(&out->meshes, md);

        Model3DObject obj;
        model3d_object_init(&obj);
        str_set(&obj.name, str_view(&part->name));
        obj.mesh_index = mesh_index;
        obj.kind = MODEL3D_PRIM_IMPORTED;
        if (part->material >= 0 && (size_t)part->material < bs.nmaterials) {
            const BlendSceneMaterial *m = &bs.materials[part->material];
            obj.color = (Model3DColor){m->color[0], m->color[1], m->color[2], m->color[3]};
            obj.roughness = m->roughness;
            obj.metallic = m->metallic;
            if (material_texture[part->material] == -2) material_texture[part->material] = import_blend_image(m, out, warnings);
            obj.texture_index = material_texture[part->material];
        }
        model3d_scene_add_object(out, &obj);
        model3d_object_free(&obj);
    }
    free(material_texture);
    str_set(&out->source_path, blend_path);
    blend_scene_free(&bs);
    return true;
}

bool model3d_blender_available(void) {
#if MEP_BLEND_IMPORT_POSIX
    const char *path_env = getenv("PATH");
    if (!path_env) return false;
    const char *p = path_env;
    for (;;) {
        const char *end = strchr(p, ':');
        const size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len) {
            Str candidate = str_from(sv_make(p, len));
            str_append(&candidate, SV_LIT("/blender"));
            const bool ok = access(str_cstr(&candidate), X_OK) == 0;
            str_free(&candidate);
            if (ok) return true;
        }
        if (!end) break;
        p = end + 1;
    }
    return false;
#else
    return false;
#endif
}

#if MEP_BLEND_IMPORT_POSIX
// A fresh empty temp file /tmp/mep-model3d-XXXXXX<suffix>; false when none could be made.
static bool make_temp_path(const char *suffix, Str *out) {
    Str tmpl = str_from_cstr("/tmp/mep-model3d-XXXXXX");
    str_append(&tmpl, sv_from_cstr(suffix));
    const int fd = mkstemps(tmpl.ptr, (int)strlen(suffix));
    if (fd < 0) {
        str_free(&tmpl);
        return false;
    }
    close(fd);
    str_free(out);
    *out = tmpl;
    return true;
}
#endif

static void set_error(Str *error, const char *msg) {
    if (error) str_set(error, sv_from_cstr(msg));
}

bool model3d_prepare_blend_job(StrView blend_path, StrList *argv, Str *script_path, Str *glb_path, Str *error) {
#if MEP_BLEND_IMPORT_POSIX
    if (!model3d_blender_available()) {
        set_error(error, "Blender not found on PATH -- install Blender, or export to .gltf/.obj from Blender first");
        return false;
    }
    Str script = STR_INIT, glb = STR_INIT;
    const bool made_script = make_temp_path(".py", &script);
    const bool made_glb = make_temp_path(".glb", &glb);
    if (!made_script || !made_glb) {
        set_error(error, "could not create a temp file for Blender conversion");
        str_free(&script);
        str_free(&glb);
        return false;
    }
    (void)fs_write_file(str_cstr(&script), sv_from_cstr(kEmbed_python_blender_export_py));
    strlist_free(argv);
    strlist_push_cstr(argv, "blender");
    strlist_push_cstr(argv, "--background");
    strlist_push_cstr(argv, "--python");
    strlist_push(argv, str_view(&script));
    strlist_push_cstr(argv, "--");
    strlist_push(argv, blend_path);
    strlist_push(argv, str_view(&glb));
    str_free(script_path);
    *script_path = script;
    str_free(glb_path);
    *glb_path = glb;
    return true;
#else
    (void)blend_path;
    (void)argv;
    (void)script_path;
    (void)glb_path;
    set_error(error, "Blender import is not supported on this build");
    return false;
#endif
}

bool model3d_finish_blend_job(StrView script_path, StrView glb_path, int exit_code, StrView child_output, Str *error) {
    Str script = str_from(script_path), glb = str_from(glb_path);
    remove(str_cstr(&script));
    uint64_t size = 0;
    const bool glb_written = fs_file_size(str_cstr(&glb), &size) && size > 0;
    bool ok = true;
    if (exit_code != 0 || !glb_written) {
        remove(str_cstr(&glb));
        if (error) {
            str_set(error, SV_LIT("Blender conversion failed"));
            if (child_output.len) {
                // Blender's startup banner/addon spam can be long; the real
                // error is almost always near the end, so keep the tail.
                const size_t start = child_output.len > 2000 ? child_output.len - 2000 : 0;
                str_append(error, SV_LIT(": "));
                str_append(error, sv_make(child_output.ptr + start, child_output.len - start));
            }
        }
        ok = false;
    }
    str_free(&script);
    str_free(&glb);
    return ok;
}

bool model3d_convert_blend_to_gltf(StrView blend_path, Str *glb_path, Str *error) {
#if MEP_BLEND_IMPORT_POSIX
    StrList argv_strs = {NULL, 0, 0};
    Str script = STR_INIT, glb = STR_INIT;
    if (!model3d_prepare_blend_job(blend_path, &argv_strs, &script, &glb, error)) return false;
    char **argv = (char **)calloc(argv_strs.len + 1, sizeof *argv);
    if (!argv) abort();
    for (size_t i = 0; i < argv_strs.len; i++) argv[i] = argv_strs.items[i].ptr;
    bool ok = false;
    int out_pipe[2];
    if (pipe(out_pipe) != 0) {
        set_error(error, "pipe() failed");
        remove(str_cstr(&script));
    } else {
        const pid_t pid = fork();
        if (pid < 0) {
            set_error(error, "fork() failed");
            close(out_pipe[0]);
            close(out_pipe[1]);
            remove(str_cstr(&script));
        } else if (pid == 0) {
            // Child: fold stdout+stderr into the pipe so a failure's message
            // reaches the caller, then exec Blender (no shell: no escaping).
            dup2(out_pipe[1], STDOUT_FILENO);
            dup2(out_pipe[1], STDERR_FILENO);
            close(out_pipe[0]);
            close(out_pipe[1]);
            execvp("blender", argv);
            _exit(127);
        } else {
            close(out_pipe[1]);
            Str child_output = STR_INIT;
            char chunk[4096];
            ssize_t n;
            while ((n = read(out_pipe[0], chunk, sizeof chunk)) > 0) str_append(&child_output, sv_make(chunk, (size_t)n));
            close(out_pipe[0]);
            int status = 0;
            waitpid(pid, &status, 0);
            const int exit_code = (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : 1;
            ok = model3d_finish_blend_job(str_view(&script), str_view(&glb), exit_code, str_view(&child_output), error);
            str_free(&child_output);
            if (ok) {
                str_free(glb_path);
                *glb_path = glb;
                glb = (Str)STR_INIT;
            }
        }
    }
    free(argv);
    strlist_free(&argv_strs);
    str_free(&script);
    str_free(&glb);
    return ok;
#else
    (void)blend_path;
    (void)glb_path;
    set_error(error, "Blender import is not supported on this build");
    return false;
#endif
}
