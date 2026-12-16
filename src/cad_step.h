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

#endif
