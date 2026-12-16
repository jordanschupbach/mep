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

#endif  // MEP_MODEL3D_BLEND_IMPORT_H
