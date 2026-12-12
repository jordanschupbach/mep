#ifndef MEP_CAD_STEP_H
#define MEP_CAD_STEP_H

#include "cad_topology.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// STEP: ISO 10303 part 21 files (plans/CAD_FEM_PLAN.md Parts F.2 and F.3).
//
// TWO LAYERS, DELIBERATELY SEPARATE. The first is the physical file
// format -- ISO 10303-21, which is a small regular grammar of entity
// instances, lists, strings, enumerations and references, and knows
// nothing about geometry. The second maps those entities onto the B-rep
// in cad_topology.h. Keeping them apart matters because almost every
// problem with a real STEP file is in the second layer: the file parses
// and then says something the reader was not expecting. A parser that
// had geometry mixed into it would report those as syntax errors.
//
// READ BEFORE WRITE, and the reason is in the plan: a corpus of real
// files is the most demanding test this kernel will face. Nothing else
// produces the shapes that fall out of twenty years of other people's
// modellers.
//
// WHAT IS SUPPORTED, precisely. The geometry and topology of
// ADVANCED_BREP_SHAPE_REPRESENTATION: cartesian points, directions,
// placements, lines, circles, ellipses and B-spline curves; planes,
// cylinders, cones, spheres, tori and B-spline surfaces; vertices,
// edges, oriented edges, edge loops, faces, shells and solids. Rational
// and non-rational B-splines both. Everything outside that is reported
// by name, with the entity's line in the file, rather than skipped.

#ifdef __cplusplus
extern "C" {
#endif

// --- The physical file --------------------------------------------------

// One parameter of an entity instance. Part 21 has exactly these kinds
// and no others, which is why this can be a closed set rather than a
// variant of everything.
typedef enum CadStepValueKind {
    CAD_STEP_UNSET,        // $
    CAD_STEP_DERIVED,      // *
    CAD_STEP_INTEGER,
    CAD_STEP_REAL,
    CAD_STEP_STRING,       // '...'
    CAD_STEP_ENUMERATION,  // .T. .F. .SOMETHING.
    CAD_STEP_BINARY,       // "0..."
    CAD_STEP_REFERENCE,    // #123
    CAD_STEP_LIST,         // (...)
    CAD_STEP_TYPED,        // NAME(...), a select or a simple-type wrapper
} CadStepValueKind;

typedef struct CadStepValue CadStepValue;
typedef struct CadStepValues {
    CadStepValue *items;
    size_t len, cap;
} CadStepValues;

// A zeroed value is an Unset one.
struct CadStepValue {
    CadStepValueKind kind;
    long long integer;
    double real;
    Str text;             // String, Enumeration, Binary, and Typed's name
    int reference;        // Reference
    CadStepValues items;  // List, and Typed's arguments
};

bool cad_step_value_is_number(const CadStepValue *value);
double cad_step_value_as_double(const CadStepValue *value);
void cad_step_value_free(CadStepValue *value);
void cad_step_values_free(CadStepValues *values);

typedef struct CadStepEntity CadStepEntity;
typedef struct CadStepEntities {
    CadStepEntity *items;
    size_t len, cap;
} CadStepEntities;

struct CadStepEntity {
    int id;
    Str type;
    CadStepValues arguments;
    // Where it was, so a complaint about it can say where to look.
    int line;
    // A complex instance -- `#1 = (A(..) B(..) C(..))` -- is how STEP
    // expresses multiple inheritance, and the rational B-splines arrive
    // this way. The parts are kept whole rather than merged, because
    // which part an argument belongs to is the only way to read it.
    CadStepEntities parts;
};

bool cad_step_entity_is_complex(const CadStepEntity *entity);
void cad_step_entity_free(CadStepEntity *entity);
void cad_step_entities_free(CadStepEntities *entities);

typedef struct CadStepEntityPtrs {
    const CadStepEntity **items;
    size_t len, cap;
} CadStepEntityPtrs;

typedef struct CadStepFile {
    // The HEADER section's entities, in order: FILE_DESCRIPTION,
    // FILE_NAME, FILE_SCHEMA.
    CadStepEntities header;
    // The DATA section, in ascending id order (ids are unique).
    CadStepEntities entities;
} CadStepFile;

void cad_step_file_free(CadStepFile *file);
// The entity with that id, or NULL.
const CadStepEntity *cad_step_file_get(const CadStepFile *file, int id);
// Every entity of a type, in id order, appended to `out`.
void cad_step_file_of_type(const CadStepFile *file, StrView type, CadStepEntityPtrs *out);
// The first FILE_SCHEMA's first name, borrowed from `file`; empty if none.
StrView cad_step_file_schema_name(const CadStepFile *file);

// Parses the physical file. Failures name the line. `out` is overwritten
// (not freed first) and holds what was read before a failure; `error` is
// replaced.
bool cad_step_parse_file(StrView text, CadStepFile *out, Str *error);
// Writes one back out. Header fields that are empty get a plausible
// default, since a STEP file with no FILE_NAME is rejected by most
// readers even though the schema allows it.
Str cad_step_write_file(const CadStepFile *file, StrView schema);

// --- Writing shapes (cad_step_write.c) ------------------------------------

typedef struct CadStepWriteOptions {
    StrView author;
    StrView organisation;
    StrView description;
    // The name the part carries in the file's product structure. Empty
    // means "mep".
    StrView product;
    // AP214 by default, which is what most receivers expect for a solid
    // whose product structure is a single part.
    StrView schema;
} CadStepWriteOptions;

/** @brief Author "mep", description "mep CAD export", AP214, the rest empty. */
CadStepWriteOptions cad_step_write_options_default(void);

// Writes the named bodies out. Analytic surfaces stay analytic: a
// cylinder is written as a CYLINDRICAL_SURFACE, not as a B-spline that
// happens to be round, because the receiving system's own fillet and
// draft operations depend on knowing that. On failure `out` is untouched
// and `error` says why; on success `error` is empty. (The header strings,
// product and body names are not escaped: see cad_step_write.c.)
bool cad_write_step_shapes(const CadModel *model, const CadEntityId *bodies, size_t body_count, Str *out, Str *error,
                           const CadStepWriteOptions *options);

// --- The shapes, read ------------------------------------------------------

typedef struct CadStepReadOptions {
    CadTolerance tolerance;
    // Build p-curves for the faces as they are read. On by default: a
    // body without them cannot be tessellated or validated, and a reader
    // that hands back something unusable is not much of a reader.
    bool build_pcurves;
    // Refuse a body that does not validate. Off by default, deliberately:
    // real files contain solids that are very slightly open, and a
    // reader that throws those away is less useful than one that hands
    // them over with the report attached.
    bool require_valid;
} CadStepReadOptions;

#define CAD_STEP_READ_OPTIONS_INIT {CAD_TOLERANCE_INIT, true, false}

typedef struct CadStepUnsupported {
    Str type;
    int count;
} CadStepUnsupported;

typedef struct CadStepReadReport {
    bool ok;
    Str error;
    // One body per MANIFOLD_SOLID_BREP (or shell-based model) found.
    CadEntityIds bodies;
    StrList body_names;
    // Entities named in the file that this reader does not map, in byte
    // order of the type. Each is reported once, with a count, because a
    // file with four hundred unsupported trimmed curves should say so in
    // one line.
    struct {
        CadStepUnsupported *items;
        size_t len, cap;
    } unsupported;
    // Problems that did not stop the read: a face whose bounds could not
    // be built, an edge with no curve. Same reasoning as `unsupported` --
    // a partly-read solid is usually worth having, and saying nothing
    // about what was dropped is not.
    StrList warnings;
} CadStepReadReport;

void cad_step_read_report_init(CadStepReadReport *report);
void cad_step_read_report_free(CadStepReadReport *report);

// Reads every solid in the file into `out` (which must own its p-curve
// table: p-curves are built over the whole model). The report
// (initialised) is reset first.
bool cad_read_step_shapes(const CadStepFile *file, CadModel *out, CadStepReadReport *report,
                          const CadStepReadOptions *options);
// The whole way, from text.
bool cad_read_step_text(StrView text, CadModel *out, CadStepReadReport *report, const CadStepReadOptions *options);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The C++ structs keep HEAD's members (the reader, the writer and the
// tests walk them); parsing and writing convert to and from the C file.
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace cad {

struct StepValue {
    enum class Kind {
        Unset,
        Derived,
        Integer,
        Real,
        String,
        Enumeration,
        Binary,
        Reference,
        List,
        Typed,
    };
    Kind kind = Kind::Unset;
    long long integer = 0;
    double real = 0.0;
    std::string text;
    int reference = 0;
    std::vector<StepValue> items;

    bool IsNumber() const { return kind == Kind::Integer || kind == Kind::Real; }
    double AsDouble() const { return kind == Kind::Integer ? static_cast<double>(integer) : real; }
};

struct StepEntity {
    int id = 0;
    std::string type;
    std::vector<StepValue> arguments;
    int line = 0;
    std::vector<StepEntity> parts;
    bool IsComplex() const { return !parts.empty(); }
};

struct StepFile {
    std::vector<StepEntity> header;
    std::map<int, StepEntity> entities;

    const StepEntity *Get(int id) const {
        const auto found = entities.find(id);
        return found == entities.end() ? nullptr : &found->second;
    }
    // Every entity of a type, in id order.
    std::vector<const StepEntity *> OfType(const std::string &type) const {
        std::vector<const StepEntity *> out;
        for (const auto &entry : entities) {
            if (entry.second.type == type) {
                out.push_back(&entry.second);
                continue;
            }
            for (const StepEntity &part : entry.second.parts) {
                if (part.type == type) {
                    out.push_back(&entry.second);
                    break;
                }
            }
        }
        return out;
    }
    std::string SchemaName() const {
        for (const StepEntity &entity : header) {
            if (entity.type != "FILE_SCHEMA") continue;
            if (entity.arguments.empty() || entity.arguments[0].items.empty()) continue;
            return entity.arguments[0].items[0].text;
        }
        return "";
    }
};

namespace step_detail {
inline StepValue FromC(const CadStepValue &c) {
    StepValue v;
    v.kind = static_cast<StepValue::Kind>(c.kind);
    v.integer = c.integer;
    v.real = c.real;
    v.text = mepc::to_std(c.text);
    v.reference = c.reference;
    v.items.reserve(c.items.len);
    for (std::size_t i = 0; i < c.items.len; ++i) v.items.push_back(FromC(c.items.items[i]));
    return v;
}
inline std::vector<StepValue> FromC(const CadStepValues &c) {
    std::vector<StepValue> out;
    out.reserve(c.len);
    for (std::size_t i = 0; i < c.len; ++i) out.push_back(FromC(c.items[i]));
    return out;
}
inline StepEntity FromC(const CadStepEntity &c) {
    StepEntity e;
    e.id = c.id;
    e.type = mepc::to_std(c.type);
    e.arguments = FromC(c.arguments);
    e.line = c.line;
    e.parts.reserve(c.parts.len);
    for (std::size_t i = 0; i < c.parts.len; ++i) e.parts.push_back(FromC(c.parts.items[i]));
    return e;
}
// Owned C copies: freed with the file.
inline void ToC(const StepValue &v, CadStepValue *c) {
    c->kind = static_cast<CadStepValueKind>(v.kind);
    c->integer = v.integer;
    c->real = v.real;
    c->text = str_from(mepc::sv(v.text));
    c->reference = v.reference;
    c->items = CadStepValues{nullptr, 0, 0};
    if (v.items.empty()) return;
    c->items.items = static_cast<CadStepValue *>(std::calloc(v.items.size(), sizeof(CadStepValue)));
    c->items.len = c->items.cap = v.items.size();
    for (std::size_t i = 0; i < v.items.size(); ++i) ToC(v.items[i], &c->items.items[i]);
}
inline void ToC(const StepEntity &e, CadStepEntity *c) {
    c->id = e.id;
    c->type = str_from(mepc::sv(e.type));
    c->line = e.line;
    c->arguments = CadStepValues{nullptr, 0, 0};
    if (!e.arguments.empty()) {
        c->arguments.items = static_cast<CadStepValue *>(std::calloc(e.arguments.size(), sizeof(CadStepValue)));
        c->arguments.len = c->arguments.cap = e.arguments.size();
        for (std::size_t i = 0; i < e.arguments.size(); ++i) ToC(e.arguments[i], &c->arguments.items[i]);
    }
    c->parts = CadStepEntities{nullptr, 0, 0};
    if (!e.parts.empty()) {
        c->parts.items = static_cast<CadStepEntity *>(std::calloc(e.parts.size(), sizeof(CadStepEntity)));
        c->parts.len = c->parts.cap = e.parts.size();
        for (std::size_t i = 0; i < e.parts.size(); ++i) ToC(e.parts[i], &c->parts.items[i]);
    }
}
}  // namespace step_detail

// Parses the physical file. Failures name the line.
inline bool ParseStepFile(const std::string &text, StepFile *out, std::string *error) {
    CadStepFile c;
    Str e = STR_INIT;
    const bool ok = cad_step_parse_file(mepc::sv(text), &c, &e);
    *out = StepFile{};
    for (std::size_t i = 0; i < c.header.len; ++i) out->header.push_back(step_detail::FromC(c.header.items[i]));
    for (std::size_t i = 0; i < c.entities.len; ++i)
        out->entities.emplace_hint(out->entities.end(), c.entities.items[i].id, step_detail::FromC(c.entities.items[i]));
    *error = mepc::take_std(e);
    cad_step_file_free(&c);
    return ok;
}
// Writes one back out.
inline std::string WriteStepFile(const StepFile &file, const std::string &schema) {
    CadStepFile c{{nullptr, 0, 0}, {nullptr, 0, 0}};
    if (!file.header.empty()) {
        c.header.items = static_cast<CadStepEntity *>(std::calloc(file.header.size(), sizeof(CadStepEntity)));
        c.header.len = c.header.cap = file.header.size();
        for (std::size_t i = 0; i < file.header.size(); ++i) step_detail::ToC(file.header[i], &c.header.items[i]);
    }
    if (!file.entities.empty()) {
        c.entities.items = static_cast<CadStepEntity *>(std::calloc(file.entities.size(), sizeof(CadStepEntity)));
        c.entities.len = c.entities.cap = file.entities.size();
        std::size_t i = 0;
        for (const auto &entry : file.entities) {
            step_detail::ToC(entry.second, &c.entities.items[i]);
            // The map's key is the id that is written.
            c.entities.items[i++].id = entry.first;
        }
    }
    Str text = cad_step_write_file(&c, mepc::sv(schema));
    cad_step_file_free(&c);
    return mepc::take_std(text);
}

// --- The shapes ----------------------------------------------------------

struct StepReadOptions {
    Tolerance tolerance;
    // Build p-curves for the faces as they are read. On by default: a
    // body without them cannot be tessellated or validated, and a reader
    // that hands back something unusable is not much of a reader.
    bool build_pcurves = true;
    // Refuse a body that does not validate. Off by default, deliberately:
    // real files contain solids that are very slightly open, and a
    // reader that throws those away is less useful than one that hands
    // them over with the report attached.
    bool require_valid = false;
};

struct StepReadReport {
    bool ok = false;
    std::string error;
    // One body per MANIFOLD_SOLID_BREP (or shell-based model) found.
    std::vector<EntityId> bodies;
    std::vector<std::string> body_names;
    // Entities named in the file that this reader does not map. Each is
    // reported once, with a count, because a file with four hundred
    // unsupported trimmed curves should say so in one line.
    std::map<std::string, int> unsupported;
    // Problems that did not stop the read: a face whose bounds could not
    // be built, an edge with no curve. Same reasoning as `unsupported` --
    // a partly-read solid is usually worth having, and saying nothing
    // about what was dropped is not.
    std::vector<std::string> warnings;
};

namespace step_detail {
inline void TakeReport(CadStepReadReport &c, StepReadReport *report) {
    *report = StepReadReport{};
    report->ok = c.ok;
    report->error = mepc::to_std(c.error);
    report->bodies.assign(c.bodies.items, c.bodies.items + c.bodies.len);
    report->body_names = mepc::to_std(c.body_names);
    for (std::size_t i = 0; i < c.unsupported.len; ++i) {
        report->unsupported[mepc::to_std(c.unsupported.items[i].type)] = c.unsupported.items[i].count;
    }
    report->warnings = mepc::to_std(c.warnings);
    cad_step_read_report_free(&c);
}
inline CadStepReadOptions ToC(const StepReadOptions &o) {
    return CadStepReadOptions{cad::ToC(o.tolerance), o.build_pcurves, o.require_valid};
}
}  // namespace step_detail

// Reads every solid in the file into `out`. The C reader runs on an owned
// copy of `out` (Model::EditInC), since it builds p-curves over all of it.
// (A StepFile is read by its map keys: an entity whose own id differs
// from its key is read as the key.)
inline bool ReadStepShapes(const StepFile &file, Model *out, StepReadReport *report,
                           const StepReadOptions &options = {}) {
    CadStepFile c{{nullptr, 0, 0}, {nullptr, 0, 0}};
    if (!file.entities.empty()) {
        c.entities.items = static_cast<CadStepEntity *>(std::calloc(file.entities.size(), sizeof(CadStepEntity)));
        c.entities.len = c.entities.cap = file.entities.size();
        std::size_t i = 0;
        for (const auto &entry : file.entities) {
            step_detail::ToC(entry.second, &c.entities.items[i]);
            c.entities.items[i++].id = entry.first;
        }
    }
    const CadStepReadOptions o = step_detail::ToC(options);
    CadStepReadReport r;
    cad_step_read_report_init(&r);
    const bool ok = out->EditInC([&](CadModel *m) { return cad_read_step_shapes(&c, m, &r, &o); });
    cad_step_file_free(&c);
    step_detail::TakeReport(r, report);
    return ok;
}
// The whole way, from text.
inline bool ReadStepText(const std::string &text, Model *out, StepReadReport *report,
                         const StepReadOptions &options = {}) {
    const CadStepReadOptions o = step_detail::ToC(options);
    CadStepReadReport r;
    cad_step_read_report_init(&r);
    const bool ok = out->EditInC([&](CadModel *m) { return cad_read_step_text(mepc::sv(text), m, &r, &o); });
    step_detail::TakeReport(r, report);
    return ok;
}

struct StepWriteOptions {
    std::string author = "mep";
    std::string organisation;
    std::string description = "mep CAD export";
    // The name the part carries in the file's product structure. Empty
    // means "mep".
    std::string product;
    // AP214 by default, which is what most receivers expect for a solid
    // whose product structure is a single part.
    std::string schema = "AUTOMOTIVE_DESIGN { 1 0 10303 214 3 1 1 }";
};

// Writes the named bodies out (cad_write_step_shapes).
inline bool WriteStepShapes(const Model &model, const std::vector<EntityId> &bodies, std::string *out,
                            std::string *error, const StepWriteOptions &options = {}) {
    const ModelCView view(model);
    const CadStepWriteOptions o{mepc::sv(options.author), mepc::sv(options.organisation),
                                mepc::sv(options.description), mepc::sv(options.product), mepc::sv(options.schema)};
    Str text = STR_INIT;
    Str e = STR_INIT;
    const bool ok = cad_write_step_shapes(view.get(), bodies.data(), bodies.size(), &text, &e, &o);
    if (ok) *out = mepc::take_std(text);
    str_free(&text);
    *error = mepc::take_std(e);
    return ok;
}
}  // namespace cad

#endif  // __cplusplus

#endif
