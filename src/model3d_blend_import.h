#ifndef MEP_MODEL3D_BLEND_IMPORT_H
#define MEP_MODEL3D_BLEND_IMPORT_H

// Blender (.blend) import for the 3D modeler: mep's own .blend reader
// (blend_scene.h) straight into a Model3DScene, or the Blender CLI
// (`blender --background` exporting a .glb, run as a job by the editor) for
// what the reader cannot convert (modifiers).

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "model3d_doc.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Case-insensitive ".blend" check (contrast model3d_is_path, the formats the gfx loaders take). */
bool model3d_is_blend_path(StrView path);

// How .blend files are imported (mep.opt.blend_importer):
//   BUILTIN -- mep's own .blend reader, no external program. The default.
//   AUTO    -- the builtin reader, falling back to the Blender CLI when it
//              fails and `blender` is on PATH.
//   BLENDER -- always the Blender CLI, e.g. when modifiers must be applied.
// Process-wide, read from any thread.
typedef enum Model3DBlendImporter { MODEL3D_BLEND_BUILTIN, MODEL3D_BLEND_AUTO, MODEL3D_BLEND_BLENDER } Model3DBlendImporter;

void model3d_set_blend_importer(Model3DBlendImporter mode);
Model3DBlendImporter model3d_blend_importer(void);
/** @brief "builtin" (or "") / "auto" / "blender" to the enum; false for anything else. */
bool model3d_parse_blend_importer(StrView name, Model3DBlendImporter *out);
const char *model3d_blend_importer_name(Model3DBlendImporter mode);

// Imports `blend_path` with the in-house reader into `out`: one object per
// (mesh object, material slot), world transforms baked into the vertices
// (Y-up, like the glTF path), base colour / roughness / metallic from each
// material, and its base-colour image when one is linked (from disk, or
// the packed copy). `warnings` (optional) is replaced by what the reader
// saw but could not convert, plus images that would not decode. False with
// *error set when the file cannot be read or holds no mesh geometry.
bool model3d_load_blend(StrView blend_path, Model3DScene *out, Str *error, StrList *warnings);
/** @brief Whether an executable `blender` is on PATH (always false off POSIX). */
bool model3d_blender_available(void);
// The Blender CLI conversion split in two for an asynchronous job: prepare
// writes the export script to a temp file and fills `argv` (replaced) and
// the temp paths; finish removes the script and checks the .glb, false
// with *error (ending in the tail of the child's output) when the
// conversion failed (the .glb is removed then).
bool model3d_prepare_blend_job(StrView blend_path, StrList *argv, Str *script_path, Str *glb_path, Str *error);
bool model3d_finish_blend_job(StrView script_path, StrView glb_path, int exit_code, StrView child_output, Str *error);
/** @brief The whole conversion, synchronously; the .glb's path in *glb_path. */
bool model3d_convert_blend_to_gltf(StrView blend_path, Str *glb_path, Str *error);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>
#include <vector>

#include "base/cxx_shim.h"

enum class BlendImporter { Builtin, Auto, Blender };

namespace model3d_blend_shim {
inline std::string Take(Str &s) { return mepc::take_std(s); }
inline std::vector<std::string> TakeList(StrList &l) {
    std::vector<std::string> out;
    for (size_t i = 0; i < l.len; i++) out.push_back(mepc::to_std(l.items[i]));
    strlist_free(&l);
    return out;
}
}  // namespace model3d_blend_shim

inline bool IsBlendPath(const std::string &path) { return model3d_is_blend_path(mepc::sv(path)); }
inline void SetBlendImporter(BlendImporter mode) { model3d_set_blend_importer(static_cast<Model3DBlendImporter>(mode)); }
inline BlendImporter GetBlendImporter() { return static_cast<BlendImporter>(model3d_blend_importer()); }
inline bool ParseBlendImporter(const std::string &name, BlendImporter *out) {
    Model3DBlendImporter m = MODEL3D_BLEND_BUILTIN;
    if (!model3d_parse_blend_importer(mepc::sv(name), &m)) return false;
    *out = static_cast<BlendImporter>(m);
    return true;
}
inline const char *BlendImporterName(BlendImporter mode) {
    return model3d_blend_importer_name(static_cast<Model3DBlendImporter>(mode));
}
inline bool LoadBlendFile(const std::string &blend_path, Scene *out, std::string *error,
                          std::vector<std::string> *warnings = nullptr) {
    Str e = STR_INIT;
    StrList w = {nullptr, 0, 0};
    const bool ok = model3d_load_blend(mepc::sv(blend_path), out, &e, warnings ? &w : nullptr);
    if (!ok && error) *error = mepc::to_std(e);
    str_free(&e);
    if (warnings && ok) *warnings = model3d_blend_shim::TakeList(w);
    else strlist_free(&w);
    return ok;
}
inline bool BlenderAvailable() { return model3d_blender_available(); }
inline bool ConvertBlendToGltf(const std::string &blend_path, std::string *out_glb_path, std::string *error) {
    Str glb = STR_INIT, e = STR_INIT;
    const bool ok = model3d_convert_blend_to_gltf(mepc::sv(blend_path), &glb, &e);
    if (ok) *out_glb_path = mepc::to_std(glb);
    if (!ok && error) *error = mepc::to_std(e);
    str_free(&glb);
    str_free(&e);
    return ok;
}
inline bool PrepareBlendConversionJob(const std::string &blend_path, std::vector<std::string> *out_argv,
                                      std::string *out_script_path, std::string *out_glb_path, std::string *error) {
    StrList argv = {nullptr, 0, 0};
    Str script = STR_INIT, glb = STR_INIT, e = STR_INIT;
    const bool ok = model3d_prepare_blend_job(mepc::sv(blend_path), &argv, &script, &glb, &e);
    if (ok) {
        *out_argv = model3d_blend_shim::TakeList(argv);
        *out_script_path = mepc::to_std(script);
        *out_glb_path = mepc::to_std(glb);
    } else {
        strlist_free(&argv);
        if (error) *error = mepc::to_std(e);
    }
    str_free(&script);
    str_free(&glb);
    str_free(&e);
    return ok;
}
inline bool FinishBlendConversionJob(const std::string &script_path, const std::string &glb_path, int exit_code,
                                     const std::string &child_output, std::string *error) {
    Str e = STR_INIT;
    const bool ok = model3d_finish_blend_job(mepc::sv(script_path), mepc::sv(glb_path), exit_code, mepc::sv(child_output), &e);
    if (!ok && error) *error = mepc::to_std(e);
    str_free(&e);
    return ok;
}
#endif

#endif  // MEP_MODEL3D_BLEND_IMPORT_H
