#include "gfx/types.h"

#include "base/mem.h"

GfxMesh *gfx_meshes_new(int count) { return (GfxMesh *)xcalloc((size_t)(count > 0 ? count : 0), sizeof(GfxMesh)); }

GfxMaterial *gfx_materials_new(int count) {
    return (GfxMaterial *)xcalloc((size_t)(count > 0 ? count : 0), sizeof(GfxMaterial));
}

GfxMaterialMap *gfx_material_maps_new(int count) {
    GfxMaterialMap *maps = (GfxMaterialMap *)xcalloc((size_t)(count > 0 ? count : 0), sizeof(GfxMaterialMap));
    for (int i = 0; i < count; i++) {
        maps[i].texture.mipmaps = 1;
        maps[i].color.a = 255;
    }
    return maps;
}
