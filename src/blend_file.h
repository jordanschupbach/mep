#ifndef MEP_BLEND_FILE_H
#define MEP_BLEND_FILE_H

// Low-level reader for Blender's .blend file format: file header, file
// blocks ("BHead"s), and the SDNA catalogue every .blend carries
// describing its own struct layouts. Reading fields *by name* through
// SDNA is what makes one reader work across Blender versions: field
// offsets, struct sizes and even which fields exist change from release
// to release, but the names of the parts we need mostly do not.
//
// Supported containers: uncompressed, gzip (Blender < 3.0 "Compress"),
// and zstd (Blender >= 3.0 "Compress", via zstd_decode.h). Supported
// headers: the classic 12-byte "BLENDER_v248" / "BLENDER-V279" form
// (4- or 8-byte pointers, little or big endian) and the 17-byte
// "BLENDER17-01v0500" form Blender 5.0 introduced (always little-endian,
// 8-byte pointers, 64-bit block lengths).
//
// The scene-level interpretation (objects, meshes, materials) lives in
// blend_scene.h; nothing here knows what a mesh is.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/map.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct BlendField {
    Str type;  // SDNA type name: "float", "Object", "ListBase", ...
    Str name;  // bare identifier: "loc", "mat", "parentinv"
    Str decl;  // SDNA declaration: "*mat", "loc[3]", "parentinv[4][4]", "(*func)()"
    size_t offset;
    size_t size;       // total bytes
    size_t elem_size;  // bytes per element (the pointer size for pointers)
    size_t count;      // product of the array dimensions
    int pointer_depth;
    bool is_float;     // float or double, not a pointer
    int struct_index;  // for an embedded (non-pointer) struct field, else -1
} BlendField;

typedef struct BlendStruct {
    Str name;
    size_t size;
    BlendField *fields;
    size_t nfields, fields_cap;
    StrMap index;  // bare name -> fields[] (size_t; the first field of a name)
    bool is_id;    // starts with `ID id` (Object, Mesh, Material, ...)
} BlendStruct;

/** @brief The field named `field`, or NULL. */
const BlendField *blend_struct_find(const BlendStruct *s, StrView field);

typedef struct BlendBlock {
    char code[5];   // "OB\0\0", "ME\0\0", "DATA", "DNA1", ...
    uint32_t sdna;  // struct index of the block's contents
    uint64_t old;   // address the data had when it was written
    size_t offset;  // byte offset of the data in the file's bytes
    size_t len;     // bytes of data
    size_t nr;      // number of struct instances
    // Index (into BlendFile::blocks) of the ID block this block belongs to:
    // DATA blocks belong to the nearest preceding non-DATA block, which
    // is the ID (Object, Mesh, ...) whose data they hold. Other blocks
    // are their own group.
    size_t group;
} BlendBlock;

/** @brief Compares the block's code, e.g. blend_block_is(b, "OB"). */
bool blend_block_is(const BlendBlock *b, const char *code);

// An old address -> block lookup tier (see blend_block_for), sorted by
// (group, address) with the first block of each key kept.
typedef struct BlendAddress {
    size_t group;
    uint64_t old;
    size_t block;
} BlendAddress;

typedef struct BlendFile {
    Str bytes;
    int version;        // 248, 279, 405, 500, ...
    int format;         // 0 classic header, 1 for "BLENDER17-01"
    size_t ptr_size;
    bool big_endian;
    const char *compression;  // "", "gzip" or "zstd"
    BlendBlock *blocks;
    size_t nblocks, blocks_cap;
    BlendStruct *structs;
    size_t nstructs;
    StrMap struct_index;  // name -> structs[] (size_t)
    BlendAddress *by_group_address, *by_id_address, *by_address;
    size_t n_by_group_address, n_by_id_address, n_by_address;
} BlendFile;

/** @brief An empty file (8-byte pointers, no blocks). */
void blend_file_init(BlendFile *f);
void blend_file_free(BlendFile *f);
/**
 * @brief Parses file bytes (compressed or not), replacing whatever `f` held. False, with
 * `*error` (when not NULL) saying why, when it is not a .blend file this reader understands.
 */
bool blend_file_parse(BlendFile *f, StrView bytes, Str *error);
/** @brief Reads `path` and parses it. */
bool blend_file_load(BlendFile *f, const char *path, Str *error);

const BlendStruct *blend_file_find_struct(const BlendFile *f, StrView name);
const BlendStruct *blend_file_struct_of(const BlendFile *f, const BlendBlock *b);

// Block whose data contains old address `ptr` (normally starts at it),
// or NULL. `*inner` (when given) receives ptr - block.old.
//
// Old addresses are only unique per ID: Blender resolves a pointer to
// DATA among the DATA blocks of the ID being read, and a pointer to
// another ID among the ID blocks (Blender 5.x writes deterministic
// per-ID addresses that really do repeat between IDs). So lookups
// take the group (BlendBlock::group) the pointer was read from, and try,
// in order: that group's blocks, the non-DATA (ID) blocks, then any
// block at all (older writers used real, globally unique addresses).
// `want_id` (the pointer is known to point at an ID) tries the ID
// blocks first.
const BlendBlock *blend_file_block_for(const BlendFile *f, uint64_t ptr, size_t group, size_t *inner, bool want_id);

// Primitive reads at absolute byte offsets, honoring file endianness.
// Out-of-range reads return 0.
uint64_t blend_read_unsigned(const BlendFile *f, size_t offset, size_t bytes);
int64_t blend_read_signed(const BlendFile *f, size_t offset, size_t bytes);
float blend_read_float(const BlendFile *f, size_t offset);
double blend_read_double(const BlendFile *f, size_t offset);
uint64_t blend_read_pointer(const BlendFile *f, size_t offset);
/** @brief Appends the NUL-terminated string starting at `offset`, at most `max` bytes, to `out`. */
void blend_read_string(const BlendFile *f, size_t offset, size_t max, Str *out);

// A struct instance inside the file: reads fields by name. A zeroed (or
// failed-lookup) view is invalid and every read on it returns the given
// default, so chains like
// `blend_view_int(blend_view_deref(ob, "data", 0), "totvert", 0, 0)` need
// no null checks in between.
typedef struct BlendView {
    const BlendFile *file;
    const BlendStruct *type;
    size_t offset;
    size_t group;  // BlendBlock::group its pointers resolve against
} BlendView;

BlendView blend_view(const BlendFile *f, const BlendStruct *s, size_t offset, size_t group);
bool blend_view_valid(BlendView v);
bool blend_view_has(BlendView v, const char *field);
// Element `index` of a numeric field (0 for scalars); integer fields
// read through blend_view_float convert, and vice versa (a float out of
// int64's range reads as INT64_MIN, as x86 truncation gives).
int64_t blend_view_int(BlendView v, const char *field, int64_t def, size_t index);
double blend_view_float(BlendView v, const char *field, double def, size_t index);
// Pointer value (old address) of a pointer field, element `index`.
uint64_t blend_view_ptr(BlendView v, const char *field, size_t index);
// A char-array field as a string (up to its first NUL), appended to `out`.
void blend_view_str(BlendView v, const char *field, Str *out);
// An embedded struct field (e.g. Object.id, Mesh.vdata).
BlendView blend_view_sub(BlendView v, const char *field);
// Follows a pointer field to the struct it points at; the struct
// type comes from the field declaration, falling back to the block's
// own SDNA type when the field is `void *`.
BlendView blend_view_deref(BlendView v, const char *field, size_t index);
// The n-th struct of the same type laid out right after this one
// (array elements in one block).
BlendView blend_view_at(BlendView v, size_t n);

// View of the struct at old address `ptr` (resolved from `group`, see
// blend_file_block_for), typed as `type` (or the block's own SDNA struct
// when `type` is NULL or empty). The view's group is the target block's group.
BlendView blend_view_at_address(const BlendFile *f, uint64_t ptr, size_t group, const char *type);

// View of the first struct in block `index` (typed by its SDNA index).
BlendView blend_view_of_block(const BlendFile *f, size_t index);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// Only blend_import_test.cpp still reads the SDNA layer from C++: a File
// that parses through the C reader and copies its struct catalogue out.
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

namespace blend {

struct Field {
    std::string type;
    std::string name;
    std::string decl;
    size_t offset = 0;
    size_t size = 0;
    size_t elem_size = 0;
    size_t count = 1;
    int pointer_depth = 0;
    bool is_float = false;
    int struct_index = -1;
};

struct Struct {
    std::string name;
    size_t size = 0;
    std::vector<Field> fields;
    std::unordered_map<std::string, size_t> index;
    bool is_id = false;

    const Field *Find(std::string_view field) const {
        auto it = index.find(std::string(field));
        return it == index.end() ? nullptr : &fields[it->second];
    }
};

class File {
public:
    File() { blend_file_init(&f_); }
    ~File() { blend_file_free(&f_); }
    File(const File &) = delete;
    File &operator=(const File &) = delete;

    bool Load(const std::string &path, std::string *error) {
        Str e = STR_INIT;
        const bool ok = blend_file_load(&f_, path.c_str(), error ? &e : nullptr);
        return Finish(ok, &e, error);
    }
    bool Parse(std::string bytes, std::string *error) {
        Str e = STR_INIT;
        const bool ok = blend_file_parse(&f_, mepc::sv(bytes), error ? &e : nullptr);
        return Finish(ok, &e, error);
    }

    int version() const { return f_.version; }
    int format_version() const { return f_.format; }
    size_t pointer_size() const { return f_.ptr_size; }
    bool big_endian() const { return f_.big_endian; }
    std::string compression() const { return f_.compression; }

    const std::vector<Struct> &structs() const { return structs_; }
    const Struct *FindStruct(std::string_view name) const {
        const BlendStruct *s = blend_file_find_struct(&f_, mepc::sv(name));
        return s ? &structs_[static_cast<size_t>(s - f_.structs)] : nullptr;
    }

private:
    bool Finish(bool ok, Str *e, std::string *error) {
        if (!ok && error) *error = mepc::to_std(*e);
        str_free(e);
        structs_.clear();
        for (size_t i = 0; i < f_.nstructs; i++) {
            const BlendStruct &cs = f_.structs[i];
            Struct st;
            st.name = mepc::to_std(cs.name);
            st.size = cs.size;
            st.is_id = cs.is_id;
            for (size_t k = 0; k < cs.nfields; k++) {
                const BlendField &cf = cs.fields[k];
                Field fd;
                fd.type = mepc::to_std(cf.type);
                fd.name = mepc::to_std(cf.name);
                fd.decl = mepc::to_std(cf.decl);
                fd.offset = cf.offset;
                fd.size = cf.size;
                fd.elem_size = cf.elem_size;
                fd.count = cf.count;
                fd.pointer_depth = cf.pointer_depth;
                fd.is_float = cf.is_float;
                fd.struct_index = cf.struct_index;
                st.index.emplace(fd.name, st.fields.size());
                st.fields.push_back(std::move(fd));
            }
            structs_.push_back(std::move(st));
        }
        return ok;
    }

    BlendFile f_;
    std::vector<Struct> structs_;
};

}  // namespace blend
#endif

#endif  // MEP_BLEND_FILE_H
