#include "view_scene.h"

#include "cad_surface.h"
#include "cad_tessellate.h"
#include "fem_animate.h"
#include "fem_result.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"

// std::min / std::max semantics: the first argument unless the second is
// strictly smaller (larger).
static double dmin(double a, double b) { return (b < a) ? b : a; }
static double dmax(double a, double b) { return (a < b) ? b : a; }

static size_t Idx(int i) { return (size_t)i; }
static float F(double v) { return (float)v; }

static void set_error(Str *error, const char *text) {
    if (error != NULL) str_set(error, sv_from_cstr(text));
}

void view_label_init(ViewLabel *label) {
    memset(label, 0, sizeof *label);
    label->color[0] = 235;
    label->color[1] = 235;
    label->color[2] = 240;
    label->color[3] = 255;
}

void view_label_free(ViewLabel *label) { str_free(&label->text); }

void view_label_copy(ViewLabel *dst, const ViewLabel *src) {
    *dst = *src;
    dst->text = str_from(str_view(&src->text));
}

void view_item_init(ViewItem *item) {
    fem_render_mesh_init(&item->mesh);
    item->name = (Str)STR_INIT;
}

void view_item_free(ViewItem *item) {
    fem_render_mesh_free(&item->mesh);
    str_free(&item->name);
}

void view_item_copy(ViewItem *dst, const ViewItem *src) {
    fem_render_mesh_copy(&dst->mesh, &src->mesh);
    dst->name = str_from(str_view(&src->name));
}

static void item_free(ViewItem *item) { view_item_free(item); }

// Appends a fresh item named `name` and returns it.
static ViewItem *push_item(ViewScene *scene, StrView name) {
    ViewItem item;
    fem_render_mesh_init(&item.mesh);
    item.name = str_from(name);
    array_push(&scene->items, item);
    return &array_last(&scene->items);
}

// Drops the last item (one a builder appended and then could not fill).
static void pop_item(ViewScene *scene) {
    item_free(&array_last(&scene->items));
    scene->items.len--;
}

// The name, or `fallback` when it is empty.
static StrView name_or(StrView name, const char *fallback) { return name.len == 0 ? sv_from_cstr(fallback) : name; }

// Appends one vertex to a mesh and returns its index.
static unsigned int push_vertex(FemRenderMesh *mesh, CadVec3 at, CadVec3 normal, const unsigned char color[4]) {
    const unsigned int index = (unsigned int)(mesh->positions.len / 3);
    array_push(&mesh->positions, F(at.x));
    array_push(&mesh->positions, F(at.y));
    array_push(&mesh->positions, F(at.z));
    array_push(&mesh->normals, F(normal.x));
    array_push(&mesh->normals, F(normal.y));
    array_push(&mesh->normals, F(normal.z));
    for (int c = 0; c < 4; ++c) array_push(&mesh->colors, color[Idx(c)]);
    return index;
}

static void finish(FemRenderMesh *mesh) {
    mesh->vertex_count = (int)(mesh->positions.len / 3);
    mesh->triangle_count = (int)(mesh->indices.len / 3);
}

void view_scene_init(ViewScene *scene) { memset(scene, 0, sizeof *scene); }

void view_scene_free(ViewScene *scene) {
    // A borrowed view (cap == 0) owns none of its elements.
    if (scene->items.cap != 0) {
        for (size_t i = 0; i < scene->items.len; ++i) item_free(&scene->items.items[i]);
        array_free(&scene->items);
    }
    if (scene->labels.cap != 0) {
        for (size_t i = 0; i < scene->labels.len; ++i) str_free(&scene->labels.items[i].text);
        array_free(&scene->labels);
    }
    str_free(&scene->units);
    str_free(&scene->caption);
    view_scene_init(scene);
}

void view_scene_copy(ViewScene *dst, const ViewScene *src) {
    *dst = *src;
    dst->items = (ViewItems){NULL, 0, 0};
    if (src->items.len > 0) array_reserve(&dst->items, src->items.len);
    for (size_t i = 0; i < src->items.len; ++i) view_item_copy(&dst->items.items[i], &src->items.items[i]);
    dst->items.len = src->items.len;
    dst->labels = (ViewLabels){NULL, 0, 0};
    if (src->labels.len > 0) array_reserve(&dst->labels, src->labels.len);
    for (size_t i = 0; i < src->labels.len; ++i) view_label_copy(&dst->labels.items[i], &src->labels.items[i]);
    dst->labels.len = src->labels.len;
    dst->units = str_from(str_view(&src->units));
    dst->caption = str_from(str_view(&src->caption));
}

bool view_scene_empty(const ViewScene *scene) { return scene->items.len == 0 && scene->labels.len == 0; }

int view_scene_triangle_count(const ViewScene *scene) {
    int total = 0;
    for (size_t i = 0; i < scene->items.len; ++i) total += (int)(scene->items.items[i].mesh.indices.len / 3);
    return total;
}

int view_scene_vertex_count(const ViewScene *scene) {
    int total = 0;
    for (size_t i = 0; i < scene->items.len; ++i) total += (int)(scene->items.items[i].mesh.positions.len / 3);
    return total;
}

bool view_scene_bounds(const ViewScene *scene, CadVec3 *low, CadVec3 *high) {
    bool any = false;
    for (size_t i = 0; i < scene->items.len; ++i) {
        const FemFloats *positions = &scene->items.items[i].mesh.positions;
        for (size_t v = 0; v + 2 < positions->len; v += 3) {
            const CadVec3 p = {(double)positions->items[v], (double)positions->items[v + 1],
                               (double)positions->items[v + 2]};
            if (!any) {
                *low = p;
                *high = p;
                any = true;
                continue;
            }
            low->x = dmin(low->x, p.x);
            low->y = dmin(low->y, p.y);
            low->z = dmin(low->z, p.z);
            high->x = dmax(high->x, p.x);
            high->y = dmax(high->y, p.y);
            high->z = dmax(high->z, p.z);
        }
    }
    // A label is somewhere too, and a scene that is only labels should
    // still frame itself rather than showing a unit box at the origin.
    for (size_t i = 0; i < scene->labels.len; ++i) {
        const CadVec3 at = scene->labels.items[i].at;
        if (!any) {
            *low = at;
            *high = at;
            any = true;
            continue;
        }
        low->x = dmin(low->x, at.x);
        low->y = dmin(low->y, at.y);
        low->z = dmin(low->z, at.z);
        high->x = dmax(high->x, at.x);
        high->y = dmax(high->y, at.y);
        high->z = dmax(high->z, at.z);
    }
    return any;
}

void view_scene_clear(ViewScene *scene) {
    for (size_t i = 0; i < scene->items.len; ++i) item_free(&scene->items.items[i]);
    array_clear(&scene->items);
    for (size_t i = 0; i < scene->labels.len; ++i) str_free(&scene->labels.items[i].text);
    array_clear(&scene->labels);
    scene->has_field = false;
    scene->field_min = 0.0;
    scene->field_max = 0.0;
    str_clear(&scene->units);
    // THE CAPTION SURVIVES, and that is a deliberate exception rather
    // than an oversight. Everything else here is derived from the items:
    // the colour range is their range, the units are their field's, and
    // a scene with no items has none of it. A caption is what the viewer
    // is *called* -- it is set once, at the top of a script, next to the
    // part it names -- and clearing it on every frame meant the title
    // vanished the first time anybody touched the slider. Setting it
    // inside the frame callback would work and is a silly thing to
    // require.
}

void view_scene_note_field(ViewScene *scene, double low, double high, StrView units_of_it) {
    if (!scene->has_field) {
        scene->has_field = true;
        scene->field_min = low;
        scene->field_max = high;
        str_set(&scene->units, units_of_it);
        return;
    }
    scene->field_min = dmin(scene->field_min, low);
    scene->field_max = dmax(scene->field_max, high);
    // TWO RESULTS, ONE COLOUR BAR, AND ONE NAME FOR IT. If the second
    // field is not the first's, the bar cannot honestly be labelled
    // either, so it is labelled neither.
    if (!sv_eq(str_view(&scene->units), units_of_it)) str_set(&scene->units, SV_LIT("mixed"));
}

bool view_scene_add_part(ViewScene *scene, const CadModel *model, CadEntityId body, const ViewPartOptions *options,
                         Str *error) {
    if (cad_model_body(model, body) == NULL) {
        set_error(error, "no such body");
        return false;
    }
    CadTessellationOptions tessellation = CAD_TESSELLATION_OPTIONS_INIT;
    if (options->chord_tolerance > 0.0) {
        tessellation.chord_tolerance = options->chord_tolerance;
    } else {
        // A THOUSANDTH OF THE BODY'S OWN DIAGONAL. An absolute default
        // is right for exactly one size of part and never the one in
        // front of you: 1e-2 gives a 10 mm hole a handful of facets and
        // a 10 m plate more triangles than it can draw.
        CadBox3 box = cad_box3_empty();
        for (size_t f = 0; f < model->faces.len; ++f) {
            const CadSurface *surface = cad_model_surface_at(model, model->faces.items[f].surface);
            if (surface == NULL) continue;
            double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
            cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
            for (int i = 0; i <= 2; ++i) {
                for (int j = 0; j <= 2; ++j) {
                    cad_box3_expand(&box, cad_surface_point(surface, u_lo + (u_hi - u_lo) * i * 0.5,
                                                            v_lo + (v_hi - v_lo) * j * 0.5));
                }
            }
        }
        const double diagonal = cad_v3_length(cad_v3_sub(cad_box3_max(&box), cad_box3_min(&box)));
        tessellation.chord_tolerance = (diagonal > 0.0 ? diagonal : 1.0) * 1e-3;
    }
    CadTessellationMesh mesh;
    memset(&mesh, 0, sizeof mesh);
    Str ignored = STR_INIT;
    if (!cad_tessellate_body(model, body, &tessellation, &mesh, &ignored)) {
        if (error != NULL) {
            if (ignored.len == 0) str_set(error, SV_LIT("the body could not be tessellated"));
            else str_set(error, str_view(&ignored));
        }
        str_free(&ignored);
        cad_tessellation_mesh_free(&mesh);
        return false;
    }
    str_free(&ignored);
    ViewItem *item = push_item(scene, name_or(options->name, "part"));
    for (size_t v = 0; v < mesh.positions.len; ++v) {
        const CadVec3 normal = v < mesh.normals.len ? mesh.normals.items[v] : cad_v3(0, 0, 1);
        push_vertex(&item->mesh, mesh.positions.items[v], normal, options->color);
    }
    for (size_t i = 0; i < mesh.indices.len; ++i) array_push(&item->mesh.indices, (unsigned int)mesh.indices.items[i]);
    if (options->facets) {
        for (size_t t = 0; t + 2 < mesh.indices.len; t += 3) {
            for (int e = 0; e < 3; ++e) {
                array_push(&item->mesh.line_indices, (unsigned int)mesh.indices.items[t + Idx(e)]);
                array_push(&item->mesh.line_indices, (unsigned int)mesh.indices.items[t + Idx((e + 1) % 3)]);
            }
        }
    }
    finish(&item->mesh);
    cad_tessellation_mesh_free(&mesh);
    return true;
}

bool view_scene_add_result(ViewScene *scene, const FemAnalysisModel *model, const CadVec3 *displacement,
                           size_t displacement_count, const FemStressField *stress, const ViewResultOptions *options,
                           Str *error) {
    Str scratch = STR_INIT;
    Str *err = error != NULL ? error : &scratch;
    CadDoubles values = {NULL, 0, 0};
    FemStrength strength = {0.0, 0.0};
    strength.tensile = options->strength;
    if (!fem_sample_field(model, displacement, displacement_count, stress, options->field, &strength, &values, err)) {
        free(values.items);
        str_free(&scratch);
        return false;
    }
    const char *field_name = fem_scalar_field_name(options->field);
    ViewItem *item = push_item(scene, name_or(options->name, field_name));
    if (!fem_render_surface(model, displacement, displacement_count, values.items, values.len, &options->render,
                            &item->mesh, err)) {
        pop_item(scene);
        free(values.items);
        str_free(&scratch);
        return false;
    }
    view_scene_note_field(scene, item->mesh.field_min, item->mesh.field_max, sv_from_cstr(field_name));
    free(values.items);
    str_free(&scratch);
    return true;
}

bool view_scene_add_mode(ViewScene *scene, const FemAnalysisModel *model, const FemModalResult *modes, int mode,
                         double phase, double amplitude_fraction, const FemRenderOptions *render, StrView name,
                         Str *error) {
    if (mode < 0 || mode >= (int)modes->shape.len) {
        set_error(error, "no such mode");
        return false;
    }
    const CadVec3s *shape = &modes->shape.items[Idx(mode)];
    if ((int)shape->len != fem_analysis_model_node_count(model)) {
        set_error(error, "the mode shape does not match the model");
        return false;
    }
    // The amplitude from the geometry, not from the eigenvector -- see
    // the note in the header and the longer one in fem_animate.h.
    CadVec3 low = {0, 0, 0};
    CadVec3 high = {0, 0, 0};
    if (model->nodes.len != 0) {
        low = model->nodes.items[0];
        high = low;
        for (size_t n = 0; n < model->nodes.len; ++n) {
            const CadVec3 p = model->nodes.items[n];
            low.x = dmin(low.x, p.x);
            low.y = dmin(low.y, p.y);
            low.z = dmin(low.z, p.z);
            high.x = dmax(high.x, p.x);
            high.y = dmax(high.y, p.y);
            high.z = dmax(high.z, p.z);
        }
    }
    const CadVec3 span = cad_v3_sub(high, low);
    const double diagonal = sqrt(cad_v3_dot(span, span));
    double peak = 0.0;
    for (size_t n = 0; n < shape->len; ++n) peak = dmax(peak, sqrt(cad_v3_dot(shape->items[n], shape->items[n])));
    const double scale = peak > 0.0 ? amplitude_fraction * (diagonal > 0.0 ? diagonal : 1.0) / peak : 1.0;
    const double at = cos(phase) * scale;

    const size_t count = shape->len;
    CadVec3 *displacement = (CadVec3 *)calloc(count ? count : 1, sizeof *displacement);
    double *magnitude = (double *)calloc(count ? count : 1, sizeof *magnitude);
    for (size_t n = 0; n < count; ++n) {
        displacement[n] = cad_v3_scale(shape->items[n], at);
        // THE COLOUR IS THE MODE'S, NOT THE INSTANT'S. Colouring by the
        // displacement *at this phase* looks reasonable and is a trap:
        // a quarter of the way round the cycle the whole shape is at
        // rest, every value is zero, and the colour bar collapses to a
        // range of 2e-17 -- so scrubbing the slider makes the part fade
        // to a single colour and back for no physical reason. The
        // amplitude of the movement at a point is a property of the
        // *mode*, and it is what the colour should mean; the phase is
        // already shown, by the shape moving.
        magnitude[n] = sqrt(cad_v3_dot(shape->items[n], shape->items[n])) * scale;
    }
    FemRenderOptions options = *render;
    // The scale is already in the displacement, so the renderer must not
    // apply a second one -- and must not auto-scale, which would
    // normalise every phase to the same size and draw a mode that never
    // moves. fem_movie.h's fem_write_movie has the same note for the same
    // reason.
    options.auto_scale = false;
    options.displacement_scale = 1.0;
    Str scratch = STR_INIT;
    ViewItem *item = push_item(scene, name_or(name, "mode"));
    const bool ok = fem_render_surface(model, displacement, count, magnitude, count, &options, &item->mesh,
                                       error != NULL ? error : &scratch);
    free(displacement);
    free(magnitude);
    str_free(&scratch);
    if (!ok) {
        pop_item(scene);
        return false;
    }
    view_scene_note_field(scene, item->mesh.field_min, item->mesh.field_max, SV_LIT("amplitude"));
    return true;
}

bool view_scene_add_mesh(ViewScene *scene, const ViewRawMesh *raw, Str *error) {
    if (raw->position_count % 3 != 0) {
        set_error(error, "positions come three numbers to a vertex");
        return false;
    }
    const int vertices = (int)(raw->position_count / 3);
    if (vertices == 0) {
        set_error(error, "a mesh needs at least one vertex");
        return false;
    }
    if (raw->index_count % 3 != 0) {
        set_error(error, "indices come three to a triangle");
        return false;
    }
    if (raw->line_index_count % 2 != 0) {
        set_error(error, "line indices come two to a segment");
        return false;
    }
    if (raw->color_count != 0 && (int)raw->color_count != vertices * 4) {
        set_error(error, "colours come four bytes to a vertex, or none at all");
        return false;
    }
    for (size_t i = 0; i < raw->index_count; ++i) {
        const int index = raw->indices[i];
        if (index >= 0 && index < vertices) continue;
        set_error(error, "a triangle names a vertex that is not there");
        return false;
    }
    for (size_t i = 0; i < raw->line_index_count; ++i) {
        const int index = raw->line_indices[i];
        if (index >= 0 && index < vertices) continue;
        set_error(error, "a line names a vertex that is not there");
        return false;
    }

    ViewItem *item = push_item(scene, name_or(raw->name, "mesh"));
    for (int v = 0; v < vertices; ++v) {
        unsigned char colour[4];
        memcpy(colour, raw->color, 4);
        if (raw->color_count != 0) {
            for (int c = 0; c < 4; ++c) colour[Idx(c)] = raw->colors[Idx(v * 4 + c)];
        }
        const CadVec3 at = {raw->positions[Idx(v * 3)], raw->positions[Idx(v * 3 + 1)],
                            raw->positions[Idx(v * 3 + 2)]};
        push_vertex(&item->mesh, at, cad_v3(0, 0, 1), colour);
    }
    for (size_t i = 0; i < raw->index_count; ++i) array_push(&item->mesh.indices, (unsigned int)raw->indices[i]);
    for (size_t i = 0; i < raw->line_index_count; ++i) {
        array_push(&item->mesh.line_indices, (unsigned int)raw->line_indices[i]);
    }
    // NORMALS FROM THE TRIANGLES, because a script that hands over
    // positions and indices has not thought about normals and should not
    // have to. Area-weighted, which is the accumulation that makes a
    // smooth surface smooth without any extra input.
    float *normals = item->mesh.normals.items;
    for (size_t t = 0; t + 2 < raw->index_count; t += 3) {
        const int corner[3] = {raw->indices[t], raw->indices[t + 1], raw->indices[t + 2]};
        const int a = corner[0];
        const int b = corner[1];
        const int c = corner[2];
        const CadVec3 pa = {raw->positions[Idx(a * 3)], raw->positions[Idx(a * 3 + 1)],
                            raw->positions[Idx(a * 3 + 2)]};
        const CadVec3 pb = {raw->positions[Idx(b * 3)], raw->positions[Idx(b * 3 + 1)],
                            raw->positions[Idx(b * 3 + 2)]};
        const CadVec3 pc = {raw->positions[Idx(c * 3)], raw->positions[Idx(c * 3 + 1)],
                            raw->positions[Idx(c * 3 + 2)]};
        const CadVec3 normal = cad_v3_cross(cad_v3_sub(pb, pa), cad_v3_sub(pc, pa));
        for (int k = 0; k < 3; ++k) {
            const int at = corner[k];
            normals[Idx(at * 3 + 0)] += F(normal.x);
            normals[Idx(at * 3 + 1)] += F(normal.y);
            normals[Idx(at * 3 + 2)] += F(normal.z);
        }
    }
    if (raw->index_count != 0) {
        for (int v = 0; v < vertices; ++v) {
            // The seed normal above is still in there; it is dwarfed by
            // any real triangle and only survives for a vertex no
            // triangle uses, which is exactly when it is wanted.
            const float x = normals[Idx(v * 3)];
            const float y = normals[Idx(v * 3 + 1)];
            const float z = normals[Idx(v * 3 + 2)];
            const float length = sqrtf(x * x + y * y + z * z);
            if (length <= 0.0f) continue;
            normals[Idx(v * 3)] = x / length;
            normals[Idx(v * 3 + 1)] = y / length;
            normals[Idx(v * 3 + 2)] = z / length;
        }
    }
    finish(&item->mesh);
    return true;
}

// A line-only item, which is what every annotation is.
static FemRenderMesh *line_item(ViewScene *scene, StrView name) { return &push_item(scene, name)->mesh; }

void view_scene_add_line(ViewScene *scene, CadVec3 a, CadVec3 b, const unsigned char color[4], StrView name) {
    FemRenderMesh *mesh = line_item(scene, name_or(name, "line"));
    const unsigned int from = push_vertex(mesh, a, cad_v3(0, 0, 1), color);
    const unsigned int to = push_vertex(mesh, b, cad_v3(0, 0, 1), color);
    array_push(&mesh->line_indices, from);
    array_push(&mesh->line_indices, to);
    finish(mesh);
}

void view_scene_add_point(ViewScene *scene, CadVec3 at, double size, const unsigned char color[4], StrView name) {
    FemRenderMesh *mesh = line_item(scene, name_or(name, "point"));
    const double half = size > 0.0 ? size * 0.5 : 0.5;
    const CadVec3 axes[3] = {{half, 0, 0}, {0, half, 0}, {0, 0, half}};
    for (int i = 0; i < 3; ++i) {
        const unsigned int from = push_vertex(mesh, cad_v3_sub(at, axes[i]), cad_v3(0, 0, 1), color);
        const unsigned int to = push_vertex(mesh, cad_v3_add(at, axes[i]), cad_v3(0, 0, 1), color);
        array_push(&mesh->line_indices, from);
        array_push(&mesh->line_indices, to);
    }
    finish(mesh);
}

void view_scene_add_label(ViewScene *scene, CadVec3 at, StrView text, const unsigned char color[4]) {
    ViewLabel label;
    label.at = at;
    label.text = str_from(text);
    memcpy(label.color, color, 4);
    array_push(&scene->labels, label);
}
