#ifndef MEP_GFX_MODEL_LOADERS_H
#define MEP_GFX_MODEL_LOADERS_H

// Format-specific model importers, one per backend_native_model_<format>.c
// translation unit. NativeRenderer3DBackend::LoadModel's extension
// dispatch (backend_native_renderer3d.cpp) is their only caller.
//
// Each returns a zero GfxModel (meshCount 0) after printing a message to
// stderr when the file can't be read or holds nothing usable. A loaded
// model's arrays are malloc'd (gfx_meshes_new and friends), so
// UnloadModel/UnloadMesh release them with free().

#include "base/defaults.h"
#include "gfx/types.h"

#ifdef __cplusplus
extern "C" {
#endif

MEP_BEGIN_C_STRUCT_RETURNS
GfxModel gfx_load_obj_model(const char *path);
GfxModel gfx_load_iqm_model(const char *path);
GfxModel gfx_load_vox_model(const char *path);
GfxModel gfx_load_m3d_model(const char *path);
GfxModel gfx_load_gltf_model(const char *path);
MEP_END_C_STRUCT_RETURNS

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
namespace gfx {
inline Model LoadObjModel(const char *file_name) { return gfx_load_obj_model(file_name); }
inline Model LoadIqmModel(const char *file_name) { return gfx_load_iqm_model(file_name); }
inline Model LoadVoxModel(const char *file_name) { return gfx_load_vox_model(file_name); }
inline Model LoadM3dModel(const char *file_name) { return gfx_load_m3d_model(file_name); }
inline Model LoadGltfModel(const char *file_name) { return gfx_load_gltf_model(file_name); }
}  // namespace gfx
#endif

#endif  // MEP_GFX_MODEL_LOADERS_H
