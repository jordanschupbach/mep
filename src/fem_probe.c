#include "fem_probe.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"

// HEAD's Number(): seventeen significant digits, and the non-finite values
// spelled the way a spreadsheet reads them.
static void append_number(Str *out, double value) {
    if (!isfinite(value)) {
        str_append_cstr(out, isnan(value) ? "nan" : (value > 0.0 ? "inf" : "-inf"));
        return;
    }
    char buffer[40];
    snprintf(buffer, sizeof(buffer), "%.17g", value);
    str_append_cstr(out, buffer);
}

void fem_probe_rows_free(FemProbeRows *r) {
    for (size_t i = 0; i < r->len; ++i) array_free(&r->items[i]);
    array_free(r);
}

void fem_time_history_free(FemTimeHistory *h) {
    array_free(&h->time);
    fem_probe_rows_free(&h->value);
    array_free(&h->at);
    array_free(&h->inside);
}

void fem_table_free(FemTable *t) {
    strlist_free(&t->columns);
    fem_probe_rows_free(&t->rows);
}

static bool map_field(const FemAnalysisModel *model, const double *values, size_t value_count, const CadVec3 *at,
                      size_t at_count, CadDoubles *out, FemMapReport *report) {
    return fem_map_field(model->nodes.items, model->nodes.len, model->elements.items, model->elements.len, values,
                         value_count, at, at_count, out, report);
}

bool fem_probe_points(const FemAnalysisModel *model, const double *values, size_t value_count, const CadVec3 *at,
                      size_t at_count, FemProbes *out, Str *error) {
    array_clear(out);
    if (value_count != model->nodes.len) {
        str_set(error, sv_from_cstr("the field is not one value per node"));
        return false;
    }
    CadDoubles sampled = {NULL, 0, 0};
    FemMapReport report;
    fem_map_report_init(&report);
    if (!map_field(model, values, value_count, at, at_count, &sampled, &report)) {
        str_set(error, str_view(&report.error));
        fem_map_report_free(&report);
        array_free(&sampled);
        return false;
    }
    fem_map_report_free(&report);
    // fem_map_field reports how many points were outside and the worst
    // distance, but not *which* ones -- it was written for a mesh-to-mesh
    // transfer where the aggregate is what matters. A probe needs it per
    // point, so each is asked on its own. That is slower by the number of
    // points, which for a handful of probes is nothing and for a path of
    // a few hundred is still nothing next to the solve that produced the
    // field.
    CadDoubles ignored = {NULL, 0, 0};
    for (size_t i = 0; i < at_count; ++i) {
        FemProbe probe;
        probe.at = at[i];
        probe.value = sampled.items[i];
        probe.inside = true;
        probe.distance = 0.0;
        FemMapReport one;
        fem_map_report_init(&one);
        if (map_field(model, values, value_count, &at[i], 1, &ignored, &one)) {
            probe.inside = one.inside > 0;
            probe.distance = one.worst_distance;
        }
        fem_map_report_free(&one);
        array_push(out, probe);
    }
    array_free(&ignored);
    array_free(&sampled);
    return true;
}

// std::upper_bound over an ascending array: the first index whose value is
// greater than `want`, by the same halving search (so it agrees on any
// input, ordered or not).
static size_t upper_bound(const double *v, size_t n, double want) {
    size_t first = 0;
    size_t len = n;
    while (len > 0) {
        const size_t half = len >> 1;
        const size_t middle = first + half;
        if (want < v[middle]) {
            len = half;
        } else {
            first = middle + 1;
            len = len - half - 1;
        }
    }
    return first;
}

bool fem_probe_path(const FemAnalysisModel *model, const double *values, size_t value_count, const CadVec3 *through,
                    size_t through_count, int samples, FemPathSamples *out, Str *error) {
    array_clear(out);
    if (through_count < 2) {
        str_set(error, sv_from_cstr("a path needs at least two points"));
        return false;
    }
    if (samples < 2) {
        str_set(error, sv_from_cstr("a path plot needs at least two samples"));
        return false;
    }
    CadDoubles cumulative = {NULL, 0, 0};
    array_push(&cumulative, 0.0);
    for (size_t i = 1; i < through_count; ++i) {
        const double next = array_last(&cumulative) + cad_v3_length(cad_v3_sub(through[i], through[i - 1]));
        array_push(&cumulative, next);
    }
    const double total = array_last(&cumulative);
    if (!(total > 0.0)) {
        str_set(error, sv_from_cstr("the path has no length"));
        array_free(&cumulative);
        return false;
    }
    CadVec3s at = {NULL, 0, 0};
    CadDoubles distance = {NULL, 0, 0};
    for (int s = 0; s < samples; ++s) {
        const double want = total * (double)s / (double)(samples - 1);
        size_t segment = upper_bound(cumulative.items, cumulative.len, want);
        if (segment == 0) segment = 1;
        if (segment >= cumulative.len) segment = cumulative.len - 1;
        const double span = cumulative.items[segment] - cumulative.items[segment - 1];
        const double alpha = span > 0.0 ? (want - cumulative.items[segment - 1]) / span : 0.0;
        array_push(&at, cad_v3_add(through[segment - 1],
                                   cad_v3_scale(cad_v3_sub(through[segment], through[segment - 1]), alpha)));
        array_push(&distance, want);
    }
    array_free(&cumulative);
    FemProbes probes = {NULL, 0, 0};
    const bool ok = fem_probe_points(model, values, value_count, at.items, at.len, &probes, error);
    if (ok) {
        for (size_t i = 0; i < probes.len; ++i) {
            FemPathSample sample;
            sample.distance = distance.items[i];
            sample.at = probes.items[i].at;
            sample.value = probes.items[i].value;
            sample.inside = probes.items[i].inside;
            array_push(out, sample);
        }
    }
    array_free(&probes);
    array_free(&at);
    array_free(&distance);
    return ok;
}

bool fem_probe_time_history(const FemAnalysisModel *model, const double *times, size_t time_count,
                            const CadDoubles *states, size_t state_count, const CadVec3 *at, size_t at_count,
                            FemTimeHistory *out, Str *error) {
    fem_time_history_free(out);
    if (time_count != state_count) {
        str_set(error, sv_from_cstr("there is not one recorded state per recorded time"));
        return false;
    }
    if (time_count == 0) {
        str_set(error, sv_from_cstr("the history is empty"));
        return false;
    }
    for (size_t p = 0; p < at_count; ++p) array_push(&out->at, at[p]);
    for (size_t t = 0; t < time_count; ++t) array_push(&out->time, times[t]);
    // THE POINTS ARE LOCATED ONCE, NOT ONCE PER FRAME. Inverting the
    // isoparametric map is Newton iteration, and a history of a thousand
    // frames at ten points would run it ten thousand times for an answer
    // that cannot change: the mesh does not move between frames of a
    // thermal transient. Locating once and reusing the shape functions is
    // the difference between a probe that is instant and one that is not.
    const size_t nodes = model->nodes.len;
    double *marker = calloc(nodes + 1, sizeof(double));
    // weights[p * nodes + node]
    double *weights = calloc(at_count * nodes + 1, sizeof(double));
    bool ok = true;
    CadDoubles sampled = {NULL, 0, 0};
    for (size_t node = 0; node < nodes && ok; ++node) {
        for (size_t i = 0; i < nodes; ++i) marker[i] = 0.0;
        marker[node] = 1.0;
        FemMapReport report;
        fem_map_report_init(&report);
        if (!map_field(model, marker, nodes, at, at_count, &sampled, &report)) {
            str_set(error, str_view(&report.error));
            ok = false;
        } else {
            for (size_t p = 0; p < at_count; ++p) weights[p * nodes + node] = sampled.items[p];
        }
        fem_map_report_free(&report);
    }
    array_free(&sampled);
    if (ok) {
        FemProbes where = {NULL, 0, 0};
        ok = fem_probe_points(model, marker, nodes, at, at_count, &where, error);
        if (ok) {
            for (size_t i = 0; i < where.len; ++i) array_push(&out->inside, where.items[i].inside);
        }
        array_free(&where);
    }
    for (size_t frame = 0; frame < time_count && ok; ++frame) {
        if (states[frame].len != nodes) {
            str_set(error, sv_from_cstr("a recorded state is not one value per node"));
            ok = false;
            break;
        }
        CadDoubles row = {NULL, 0, 0};
        array_resize(&row, at_count);
        for (size_t p = 0; p < at_count; ++p) {
            double sum = 0.0;
            for (size_t node = 0; node < nodes; ++node) {
                if (weights[p * nodes + node] == 0.0) continue;
                sum += weights[p * nodes + node] * states[frame].items[node];
            }
            row.items[p] = sum;
        }
        array_push(&out->value, row);
    }
    free(marker);
    free(weights);
    return ok;
}

static void push_row(FemProbeRows *rows, const double *values, size_t count) {
    CadDoubles row = {NULL, 0, 0};
    array_resize(&row, count);
    if (count > 0) memcpy(row.items, values, count * sizeof(double));
    array_push(rows, row);
}

void fem_path_table(const FemPathSample *path, size_t count, StrView field, FemTable *out) {
    fem_table_free(out);
    strlist_push_cstr(&out->columns, "distance");
    strlist_push_cstr(&out->columns, "x");
    strlist_push_cstr(&out->columns, "y");
    strlist_push_cstr(&out->columns, "z");
    strlist_push(&out->columns, field);
    for (size_t i = 0; i < count; ++i) {
        const FemPathSample *sample = &path[i];
        const double row[5] = {sample->distance, sample->at.x, sample->at.y, sample->at.z, sample->value};
        push_row(&out->rows, row, 5);
    }
}

void fem_history_table(const FemTimeHistory *history, StrView field, FemTable *out) {
    fem_table_free(out);
    strlist_push_cstr(&out->columns, "time");
    // The name as a C string would read it: up to its first NUL.
    int name_len = 0;
    while ((size_t)name_len < field.len && field.ptr[name_len] != '\0') ++name_len;
    for (size_t p = 0; p < history->at.len; ++p) {
        char buffer[80];
        snprintf(buffer, sizeof(buffer), "%.*s at (%g, %g, %g)", name_len, name_len > 0 ? field.ptr : "",
                 history->at.items[p].x, history->at.items[p].y, history->at.items[p].z);
        strlist_push_cstr(&out->columns, buffer);
    }
    for (size_t frame = 0; frame < history->time.len; ++frame) {
        CadDoubles row = {NULL, 0, 0};
        array_push(&row, history->time.items[frame]);
        if (frame < history->value.len) {
            const CadDoubles *values = &history->value.items[frame];
            for (size_t i = 0; i < values->len; ++i) array_push(&row, values->items[i]);
        }
        array_push(&out->rows, row);
    }
}

void fem_table_to_csv(const FemTable *table, Str *out) {
    for (size_t c = 0; c < table->columns.len; ++c) {
        if (c > 0) str_push(out, ',');
        // A column name with a comma in it -- which "von Mises at (1, 2,
        // 3)" has three of -- would otherwise silently become three
        // columns, and the file would still parse.
        const StrView name = str_view(&table->columns.items[c]);
        bool quote = false;
        for (size_t i = 0; i < name.len; ++i) {
            if (name.ptr[i] == ',' || name.ptr[i] == '"' || name.ptr[i] == '\n') quote = true;
        }
        if (!quote) {
            str_append(out, name);
            continue;
        }
        str_push(out, '"');
        for (size_t i = 0; i < name.len; ++i) {
            if (name.ptr[i] == '"') str_push(out, '"');
            str_push(out, name.ptr[i]);
        }
        str_push(out, '"');
    }
    str_push(out, '\n');
    for (size_t r = 0; r < table->rows.len; ++r) {
        const CadDoubles *row = &table->rows.items[r];
        for (size_t c = 0; c < row->len; ++c) {
            if (c > 0) str_push(out, ',');
            append_number(out, row->items[c]);
        }
        str_push(out, '\n');
    }
}

static void append_spaces(Str *out, char ch, size_t n) {
    for (size_t i = 0; i < n; ++i) str_push(out, ch);
}

// One line of the table: each cell padded to its column's width.
static void org_line(Str *out, const StrList *row, const size_t *widths, size_t width) {
    str_push(out, '|');
    for (size_t c = 0; c < width; ++c) {
        const StrView cell = c < row->len ? str_view(&row->items[c]) : sv_make("", 0);
        str_push(out, ' ');
        str_append(out, cell);
        append_spaces(out, ' ', widths[c] - cell.len);
        str_append_cstr(out, " |");
    }
    str_push(out, '\n');
}

void fem_table_to_org(const FemTable *table, Str *out) {
    // Rendered with the numbers formatted first, so the column widths can
    // be measured and the table lines up in a plain text editor. An org
    // table that does not line up is still valid and is unreadable, which
    // for something being pasted into a notebook is the whole point.
    const size_t row_count = table->rows.len + 1;
    StrList *cells = calloc(row_count, sizeof(StrList));
    for (size_t c = 0; c < table->columns.len; ++c) strlist_push(&cells[0], str_view(&table->columns.items[c]));
    Str number = STR_INIT;
    for (size_t r = 0; r < table->rows.len; ++r) {
        const CadDoubles *row = &table->rows.items[r];
        for (size_t c = 0; c < row->len; ++c) {
            str_clear(&number);
            append_number(&number, row->items[c]);
            strlist_push(&cells[r + 1], str_view(&number));
        }
    }
    str_free(&number);
    size_t width = 0;
    for (size_t r = 0; r < row_count; ++r) width = (width < cells[r].len) ? cells[r].len : width;
    size_t *widths = calloc(width + 1, sizeof(size_t));
    for (size_t r = 0; r < row_count; ++r) {
        for (size_t c = 0; c < cells[r].len; ++c) {
            const size_t size = cells[r].items[c].len;
            widths[c] = (widths[c] < size) ? size : widths[c];
        }
    }
    org_line(out, &cells[0], widths, width);
    str_push(out, '|');
    for (size_t c = 0; c < width; ++c) {
        append_spaces(out, '-', widths[c] + 2);
        str_push(out, '+');
    }
    if (out->len > 0 && out->ptr[out->len - 1] == '+') out->ptr[out->len - 1] = '|';
    str_push(out, '\n');
    for (size_t r = 1; r < row_count; ++r) org_line(out, &cells[r], widths, width);
    for (size_t r = 0; r < row_count; ++r) strlist_free(&cells[r]);
    free(cells);
    free(widths);
}
