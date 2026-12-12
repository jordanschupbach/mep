#include "cad_fem_methods.h"

#include <string.h>

#include "base/thread.h"

// Part K's method table. See cad_fem_methods.h for why it is here rather
// than beside the session that implements it.

// Which calls change nothing. A list rather than a flag written into
// each entry above, because it is short, because it reads as one
// statement about the surface, and because a flag buried in a
// twenty-line initialiser is the kind of thing that gets copied wrong
// when an entry is duplicated to make the next one.
static const char *const kReadOnly[] = {
    "part.list",    "part.info",  "part.faces", "part.edges", "part.face_at",
    "part.edge_at", "part.mass",  "part.validate",
    "fem.summary", "fem.field", "fem.probe", "fem.path",    "fem.animate", "fem.nodes",
};

static bool read_only(const char *name) {
    for (size_t i = 0; i < sizeof kReadOnly / sizeof kReadOnly[0]; i++)
        if (strcmp(kReadOnly[i], name) == 0) return true;
    return false;
}

static const CadFemParameter kParams0[] = {
    {"title", "string", false, "A name for the document."},
};
static const CadFemParameter kParams1[] = {
    {"document", "number", true, "The document handle."},
};
static const CadFemParameter kParams3[] = {
    {"document", "number", true, "The document handle."},
    {"size", "array", true, "Its extent, [x, y, z]."},
    {"at", "array", false, "The minimum corner, [x, y, z]. Defaults to the origin."},
};
static const CadFemParameter kParams4[] = {
    {"document", "number", true, "The document handle."},
    {"radius", "number", true, "Its radius."},
    {"height", "number", true, "Its height along the axis."},
    {"at", "array", false, "The centre of the base. Defaults to the origin."},
    {"axis", "array", false, "The axis direction. Defaults to +z."},
};
static const CadFemParameter kParams5[] = {
    {"document", "number", true, "The document handle."},
    {"radius", "number", true, "Its radius."},
    {"at", "array", false, "Its centre. Defaults to the origin."},
};
static const CadFemParameter kParams6[] = {
    {"document", "number", true, "The document handle."},
    {"op", "string", true, "One of union, difference, intersection."},
    {"a", "number", true, "The first body."},
    {"b", "number", true, "The second body."},
};
static const CadFemParameter kParams7[] = {
    {"document", "number", true, "The document handle."},
    {"body", "number", true, "The body to hollow."},
    {"thickness", "number", true, "The wall thickness."},
    {"open_faces", "array", false, "Face handles to leave open."},
};
static const CadFemParameter kParams8[] = {
    {"document", "number", true, "The document handle."},
};
static const CadFemParameter kParams9[] = {
    {"document", "number", true, "The document handle."},
    {"body", "number", true, "The body."},
};
static const CadFemParameter kParams10[] = {
    {"document", "number", true, "The document handle."},
    {"body", "number", true, "The body."},
    {"along", "array", false, "Keep only the edges running along this direction."},
};
static const CadFemParameter kParams11[] = {
    {"document", "number", true, "The document handle."},
    {"body", "number", true, "The body."},
    {"point", "array", true, "Look for the edge nearest here."},
    {"along", "array", false, "Consider only edges running along this direction."},
};
static const CadFemParameter kParams12[] = {
    {"document", "number", true, "The document handle."},
    {"body", "number", true, "The body."},
    {"normal", "array", true, "The direction to look along."},
};
static const CadFemParameter kParams13[] = {
    {"document", "number", true, "The document handle."},
    {"body", "number", true, "The body."},
    {"density", "number", false, "kg/m^3. Defaults to 1, so mass equals volume."},
};
static const CadFemParameter kParams14[] = {
    {"document", "number", true, "The document handle."},
    {"body", "number", true, "The body."},
};
static const CadFemParameter kParams15[] = {
    {"document", "number", true, "The document handle."},
    {"path", "string", true, "Where to write it."},
    {"format", "string", false, "step, stl, obj or gltf. Defaults to the extension."},
    {"body", "number", false, "One body, or every body if omitted."},
};
static const CadFemParameter kParams16[] = {
    {"path", "string", true, "The file to read."},
    {"format", "string", false, "step or mepcad. Defaults to the extension."},
};
static const CadFemParameter kParams17[] = {
    {"document", "number", true, "The document handle."},
    {"body", "number", true, "The body to mesh."},
    {"size", "number", false, "Target element size. Defaults to the model's own scale."},
    {"order", "number", false, "1 for Tet4, 2 for curved Tet10. Defaults to 1."},
    {"method", "string", false, "tetrahedra (the default) or sweep, which needs a prismatic body and gives Hex8."},
    {"layers", "number", false, "Elements along a sweep. Defaults to the sizing field."},
};
static const CadFemParameter kParams18[] = {
    {"document", "number", true, "The document handle."},
    {"name", "string", false, "A name for it."},
};
static const CadFemParameter kParams19[] = {
    {"study", "number", true, "The study handle."},
    {"youngs_modulus", "number", false, "Pa. Defaults to steel."},
    {"poissons_ratio", "number", false, "Defaults to 0.3."},
    {"density", "number", false, "kg/m^3. Defaults to 7850."},
    {"thermal_expansion", "number", false, "1/K."},
    {"name", "string", false, "A name for the material."},
};
static const CadFemParameter kParams20[] = {
    {"study", "number", true, "The study handle."},
    {"face", "number", false, "The face to hold."},
    {"edge", "number", false, "The edge to hold, instead of a face."},
    {"fixed", "array", false, "Which of x, y, z are held. Defaults to all three."},
};
static const CadFemParameter kParams21[] = {
    {"study", "number", true, "The study handle."},
    {"kind", "string", true, "force, pressure, traction or gravity."},
    {"face", "number", false, "The face, for everything but gravity."},
    {"magnitude", "number", false, "Pa, for a pressure."},
    {"vector", "array", false, "The force, traction or acceleration."},
};
static const CadFemParameter kParams22[] = {
    {"study", "number", true, "The study handle."},
    {"mesh", "number", true, "The mesh handle."},
};
static const CadFemParameter kParams23[] = {
    {"study", "number", true, "The study handle."},
    {"mesh", "number", true, "The mesh handle."},
    {"modes", "number", false, "How many. Defaults to 6."},
};
static const CadFemParameter kParams24[] = {
    {"study", "number", true, "The study handle."},
    {"body", "number", true, "The body to mesh each cycle."},
    {"size", "number", false, "The starting element size."},
    {"target", "number", false, "The relative energy-norm error to aim for."},
    {"cycles", "number", false, "How many at most. Defaults to 3."},
};
static const CadFemParameter kParams25[] = {
    {"result", "number", true, "The result handle."},
};
static const CadFemParameter kParams26[] = {
    {"result", "number", true, "The result handle."},
    {"field", "string", true, "von_mises, displacement, max_principal and so on."},
};
static const CadFemParameter kParams27[] = {
    {"result", "number", true, "The result handle."},
    {"field", "string", true, "Which field."},
    {"points", "array", true, "An array of [x, y, z]."},
};
static const CadFemParameter kParams28[] = {
    {"result", "number", true, "The result handle."},
    {"field", "string", true, "Which field."},
    {"from", "array", true, "The start point."},
    {"to", "array", true, "The end point."},
    {"samples", "number", false, "How many. Defaults to 20."},
};
static const CadFemParameter kParams29[] = {
    {"result", "number", true, "A result from fem.modal."},
    {"mode", "number", false, "Which mode, from zero. Defaults to the first."},
    {"frames", "number", false, "How many. Defaults to 24."},
    {"amplitude", "number", false, "Peak movement as a fraction of the diagonal."},
};
static const CadFemParameter kParams30[] = {
    {"result", "number", true, "The result handle."},
};
static const CadFemParameter kParams31[] = {
    {"result", "number", true, "The result handle."},
    {"path", "string", true, "Where to write the film."},
    {"field", "string", false, "Which field colours it. Defaults to von_mises,"
     " or displacement for a modal result."},
    {"mode", "number", false, "For a modal result, which mode. Defaults to the first."},
    {"frames", "number", false, "How many. Defaults to 36."},
    {"fps", "number", false, "Frames per second. Defaults to 20."},
    {"width", "number", false, "Pixels. Defaults to 720."},
    {"height", "number", false, "Pixels. Defaults to 540."},
    {"amplitude", "number", false, "Peak movement as a fraction of the diagonal."},
    {"yaw", "number", false, "Camera bearing in degrees."},
    {"pitch", "number", false, "Camera elevation in degrees."},
    {"orbit", "bool", false, "Turn the camera a full circle over the film."},
    {"caption", "string", false, "A line of text along the top."},
    {"color_map", "string", false, "viridis, blue_to_red or greyscale."},
};
static const CadFemParameter kParams32[] = {
    {"result", "number", true, "The result handle."},
    {"path", "string", true, "Where to write the picture."},
    {"field", "string", false, "Which field colours it."},
    {"mode", "number", false, "For a modal result, which mode to draw at its extreme."},
    {"width", "number", false, "Pixels. Defaults to 720."},
    {"height", "number", false, "Pixels. Defaults to 540."},
    {"amplitude", "number", false, "Peak movement as a fraction of the diagonal."},
    {"yaw", "number", false, "Camera bearing in degrees."},
    {"pitch", "number", false, "Camera elevation in degrees."},
    {"caption", "string", false, "A line of text along the top."},
    {"color_map", "string", false, "viridis, blue_to_red or greyscale."},
};
static const CadFemParameter kParams33[] = {
    {"result", "number", true, "The result handle."},
    {"field", "string", true, "Which field."},
    {"path", "string", true, "Where to write it."},
    {"format", "string", false, "csv or org. Defaults to the extension."},
    {"from", "array", false, "A path start; omit to export every node."},
    {"to", "array", false, "A path end."},
    {"samples", "number", false, "Path samples."},
};

static CadFemMethod g_methods[] = {
    // --- Documents and primitives ------------------------------------
    {"part.new", "Opens an empty CAD document and returns its handle.",
     kParams0, 1, "{document}", false},
    {"part.close", "Closes a document and everything built on it.",
     kParams1, 1, "{closed}", false},
    {"part.list", "Lists open documents, studies, meshes and results.",
     NULL, 0, "{documents, studies, meshes, results}", false},
    {"part.box", "Adds a rectangular block.",
     kParams3, 3, "{body}", false},
    {"part.cylinder", "Adds a cylinder.",
     kParams4, 5, "{body}", false},
    {"part.sphere", "Adds a sphere.",
     kParams5, 3, "{body}", false},
    {"part.boolean", "Combines two bodies and replaces them with the result.",
     kParams6, 4, "{body}", false},
    {"part.shell", "Hollows a body out to a wall thickness.",
     kParams7, 4, "{body}", false},
    // --- Interrogation ------------------------------------------------
    {"part.info", "Counts what a document holds.",
     kParams8, 1, "{bodies, faces, edges, vertices}", false},
    {"part.faces", "Lists a body's faces: a normal, and where each one actually is.",
     kParams9, 2, "{faces: [{id, point, normal, centroid, low, high}]}", false},
    {"part.edges", "Lists a body's edges, with a point, a direction and a length on each.",
     kParams10, 3, "{edges: [{id, point, direction, from, to, length}]}", false},
    {"part.edge_at", "Finds the edge nearest a point, which is how a script names one.",
     kParams11, 4, "{edge, point, direction, from, to, length, distance}", false},
    {"part.face_at", "Finds the face whose outward normal is nearest a direction.",
     kParams12, 3, "{face, point, normal, agreement}", false},
    {"part.mass", "Volume, area, centre of mass and inertia of a body.",
     kParams13, 3, "{volume, area, mass, centroid, inertia, principal}", false},
    {"part.validate", "Checks a body's topology and geometry.",
     kParams14, 2, "{ok, problems}", false},
    // --- Files ----------------------------------------------------------
    {"part.export", "Writes a body to STEP, STL, OBJ or glTF.",
     kParams15, 4, "{path, bytes, format}", false},
    {"part.import", "Reads a STEP file, or a .mepcad feature tree, into a new document.",
     kParams16, 2, "{document, bodies, warnings, features, volume}", false},
    // --- Meshing and studies ---------------------------------------------
    {"fem.mesh", "Meshes a body, into tetrahedra or by sweeping a profile into hexahedra.",
     kParams17, 6, "{mesh, nodes, elements, shape, order, worst_dihedral, target_size}", false},
    {"fem.study", "Starts a study on a document.",
     kParams18, 2, "{study}", false},
    {"fem.material", "Sets the study's material.",
     kParams19, 6, "{materials}", false},
    {"fem.support", "Holds a face, or an edge -- which is what a simple support is.",
     kParams20, 4, "{supports}", false},
    {"fem.load", "Applies a load to a face, or gravity to the whole model.",
     kParams21, 5, "{loads}", false},
    // --- Solving ----------------------------------------------------------
    {"fem.solve", "Runs a linear static solve.",
     kParams22, 2, "{result, nodes, elements, max_displacement, max_von_mises, strain_energy,"
     " equilibrium_residual, relative_error}", false},
    {"fem.modal", "Finds natural frequencies and mode shapes.",
     kParams23, 3, "{result, frequencies, rigid_body_modes}", false},
    {"fem.adapt", "Meshes, solves, estimates the error and refines, repeatedly.",
     kParams24, 5, "{result, cycles, reached_target, stopped_early, stop_reason}", false},
    // --- Reading results ----------------------------------------------------
    {"fem.summary", "Everything scalar about a result.",
     kParams25, 1, "{nodes, elements, max_displacement, max_von_mises, strain_energy, relative_error}", false},
    {"fem.field", "The range of one field over a result.",
     kParams26, 2, "{field, min, max, min_node, max_node, at_min, at_max}", false},
    {"fem.probe", "Reads a field at points.",
     kParams27, 3, "{probes: [{at, value, inside, distance}]}", false},
    {"fem.path", "Samples a field along a line, for plotting.",
     kParams28, 5, "{rows: [{distance, at, value}], csv}", false},
    {"fem.animate", "Frames of a mode shape, as displacement per node.",
     kParams29, 4, "{frames, period, amplitude_scale, displacement}", false},
    {"fem.nodes", "The result's node coordinates, three numbers per node.",
     kParams30, 1, "{count, nodes}", false},
    {"fem.movie", "Renders a result as a playable Motion-JPEG .mov.",
     kParams31, 14, "{path, frames, seconds, width, height, field_min, field_max, bytes}", false},
    {"fem.image", "Renders one frame of a result as a PNG.",
     kParams32, 11, "{path, width, height, field_min, field_max, bytes}", false},
    {"fem.export", "Writes a path plot or a field to CSV or an org table.",
     kParams33, 7, "{path, rows, format}", false},
};

static const size_t kMethodCount = sizeof g_methods / sizeof g_methods[0];

static void fill_read_only(void) {
    for (size_t i = 0; i < kMethodCount; i++) g_methods[i].read_only = read_only(g_methods[i].name);
}

const CadFemMethod *cad_fem_methods(size_t *count) {
    static Once once = ONCE_INIT;
    once_run(&once, fill_read_only);
    *count = kMethodCount;
    return g_methods;
}

const CadFemMethod *cad_fem_find_method(StrView name) {
    size_t count = 0;
    const CadFemMethod *methods = cad_fem_methods(&count);
    for (size_t i = 0; i < count; i++)
        if (sv_eq_cstr(name, methods[i].name)) return &methods[i];
    return NULL;
}

// `part.box` -> `mep_part_box`, the MCP tool name; and `mep.part_box`, the
// Lua one. Both are mechanical from the method name, which is why the
// documentation can state the rule once instead of listing three names
// per entry.
static void append_underscored(Str *out, const char *method) {
    for (const char *p = method; *p; p++) str_push(out, *p == '.' ? '_' : *p);
}

static void append_signature(Str *out, const CadFemMethod *method) {
    append_underscored(out, method->name);
    str_push(out, '(');
    for (size_t p = 0; p < method->param_count; p++) {
        if (p) str_append_cstr(out, ", ");
        str_append_cstr(out, method->params[p].name);
        if (!method->params[p].required) str_push(out, '?');
    }
    str_push(out, ')');
}

static const char *heading_of(const CadFemMethod *method) {
    return strncmp(method->name, "cad", 3) == 0 ? "Geometry" : "Analysis";
}

void cad_fem_markdown_reference(Str *out) {
    size_t count = 0;
    const CadFemMethod *methods = cad_fem_methods(&count);
    str_clear(out);
    str_appendf(out,
                "The CAD kernel and finite-element solver, as %zu methods. Each one is reachable three ways, with\n"
                "the name mechanically derived from the method: `part.box` is the agent-RPC\n"
                "method, `mep_part_box` the MCP tool, and `mep.part_box` the Lua function. All\n"
                "three go to one implementation (`src/cad_fem_api.cpp`) driven by one table\n"
                "(`src/cad_fem_methods.cpp`), and this section is generated from that table --\n"
                "run `just cad-fem-docs` after changing it.\n\n"
                "Handles are integers and share one counter across documents, studies, meshes\n"
                "and results, so a handle of one kind is never mistaken for another. Closing a\n"
                "document closes everything built on it.\n",
                count);
    const char *section = "";
    for (size_t m = 0; m < count; m++) {
        const CadFemMethod *method = &methods[m];
        const char *heading = heading_of(method);
        if (strcmp(heading, section) != 0) {
            section = heading;
            str_appendf(out, "\n### %s\n\n", heading);
        }
        str_append_cstr(out, "- `");
        append_signature(out, method);
        str_appendf(out, "`%s -- %s\n", method->read_only ? " (read-only)" : "", method->summary);
        for (size_t p = 0; p < method->param_count; p++) {
            const CadFemParameter *parameter = &method->params[p];
            str_appendf(out, "  - `%s` (%s%s) -- %s\n", parameter->name, parameter->type,
                        parameter->required ? ", required" : ", optional", parameter->summary);
        }
        str_appendf(out, "  - returns `%s`\n", method->returns);
    }
}

void cad_fem_org_reference(Str *out) {
    size_t count = 0;
    const CadFemMethod *methods = cad_fem_methods(&count);
    str_clear(out);
    const char *section = "";
    for (size_t m = 0; m < count; m++) {
        const CadFemMethod *method = &methods[m];
        const char *heading = heading_of(method);
        if (strcmp(heading, section) != 0) {
            section = heading;
            str_appendf(out, "\n** %s\n\n", heading);
        }
        str_append_cstr(out, "*** ");
        append_signature(out, method);
        str_push(out, '\n');
        if (method->read_only) str_append_cstr(out, "Read-only.\n");
        str_appendf(out, "%s\n\n", method->summary);
        if (method->param_count) {
            str_append_cstr(out, "| parameter | type | | meaning |\n|---|---|---|---|\n");
            for (size_t p = 0; p < method->param_count; p++) {
                const CadFemParameter *parameter = &method->params[p];
                str_appendf(out, "| =%s= | %s | %s | %s |\n", parameter->name, parameter->type,
                            parameter->required ? "required" : "optional", parameter->summary);
            }
            str_push(out, '\n');
        }
        str_appendf(out, "Returns =%s=.\n", method->returns);
    }
}
