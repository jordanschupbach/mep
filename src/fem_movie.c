#include "fem_movie.h"

#include "jpeg_codec.h"
#include "mov_container.h"
#include "png_codec.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/sort.h"

static size_t Idx(int i) { return (size_t)i; }

// std::min / std::max semantics: the first argument unless the second is
// strictly smaller (larger).
static int imin(int a, int b) { return (b < a) ? b : a; }
static int imax(int a, int b) { return (a < b) ? b : a; }
static double dmin(double a, double b) { return (b < a) ? b : a; }
static double dmax(double a, double b) { return (a < b) ? b : a; }

// A double to int, truncating, as HEAD's static_cast<int> did -- except
// that a NaN or a value outside int's range, which that cast left
// undefined, gives INT_MIN: the value x86's conversion produces, so the
// pictures are the ones HEAD drew on the machines it ran on. A vertex at
// a NaN or a far-off projected position is how those arise.
static int to_int(double v) { return (v >= -2147483648.0 && v < 2147483648.0) ? (int)v : INT_MIN; }

// --- The legend's typeface -------------------------------------------------
//
// Five by seven, capitals only, drawn as pictures rather than stored as a
// table of hex. A hex table is unreviewable: nobody can see that
// 0x7E,0x11,0x11,0x11,0x7E is an 'A', so nobody can see when it is not,
// and a typo in one becomes a permanently misspelt axis label that
// everybody stops noticing. The cost is a few dozen lines of source and
// a one-off decode at first use.
//
// Capitals only because the whole character set has to be drawn by hand
// and lowercase would double that for a colour bar reading "MAX 1.67E+07"
// -- which wants capitals anyway. Lowercase input is folded up.
static const char *const kGlyphArt[] = {
    /* ' ' */ ".....:.....:.....:.....:.....:.....:.....",
    /* '!' */ "..X..:..X..:..X..:..X..:..X..:.....:..X..",
    /* '"' */ ".X.X.:.X.X.:.....:.....:.....:.....:.....",
    /* '#' */ ".X.X.:.X.X.:XXXXX:.X.X.:XXXXX:.X.X.:.X.X.",
    /* '$' */ "..X..:.XXXX:X.X..:.XXX.:..X.X:XXXX.:..X..",
    /* '%' */ "XX..X:XX..X:...X.:..X..:.X...:X..XX:X..XX",
    /* '&' */ ".XX..:X..X.:X.X..:.X...:X.X.X:X..X.:.XX.X",
    /* '\''*/ "..X..:..X..:.....:.....:.....:.....:.....",
    /* '(' */ "...X.:..X..:.X...:.X...:.X...:..X..:...X.",
    /* ')' */ ".X...:..X..:...X.:...X.:...X.:..X..:.X...",
    /* '*' */ ".....:X.X.X:.XXX.:XXXXX:.XXX.:X.X.X:.....",
    /* '+' */ ".....:..X..:..X..:XXXXX:..X..:..X..:.....",
    /* ',' */ ".....:.....:.....:.....:..X..:..X..:.X...",
    /* '-' */ ".....:.....:.....:XXXXX:.....:.....:.....",
    /* '.' */ ".....:.....:.....:.....:.....:.XX..:.XX..",
    /* '/' */ "....X:...X.:..X..:..X..:.X...:X....:X....",
    /* '0' */ ".XXX.:X...X:X..XX:X.X.X:XX..X:X...X:.XXX.",
    /* '1' */ "..X..:.XX..:..X..:..X..:..X..:..X..:.XXX.",
    /* '2' */ ".XXX.:X...X:....X:...X.:..X..:.X...:XXXXX",
    /* '3' */ "XXXXX:...X.:..X..:...X.:....X:X...X:.XXX.",
    /* '4' */ "...X.:..XX.:.X.X.:X..X.:XXXXX:...X.:...X.",
    /* '5' */ "XXXXX:X....:XXXX.:....X:....X:X...X:.XXX.",
    /* '6' */ "..XX.:.X...:X....:XXXX.:X...X:X...X:.XXX.",
    /* '7' */ "XXXXX:....X:...X.:..X..:.X...:.X...:.X...",
    /* '8' */ ".XXX.:X...X:X...X:.XXX.:X...X:X...X:.XXX.",
    /* '9' */ ".XXX.:X...X:X...X:.XXXX:....X:...X.:.XX..",
    /* ':' */ ".....:.XX..:.XX..:.....:.XX..:.XX..:.....",
    /* ';' */ ".....:.XX..:.XX..:.....:.XX..:..X..:.X...",
    /* '<' */ "...X.:..X..:.X...:X....:.X...:..X..:...X.",
    /* '=' */ ".....:.....:XXXXX:.....:XXXXX:.....:.....",
    /* '>' */ ".X...:..X..:...X.:....X:...X.:..X..:.X...",
    /* '?' */ ".XXX.:X...X:....X:...X.:..X..:.....:..X..",
    /* '@' */ ".XXX.:X...X:X.XXX:X.X.X:X.XXX:X....:.XXX.",
    /* 'A' */ "..X..:.X.X.:X...X:X...X:XXXXX:X...X:X...X",
    /* 'B' */ "XXXX.:X...X:X...X:XXXX.:X...X:X...X:XXXX.",
    /* 'C' */ ".XXX.:X...X:X....:X....:X....:X...X:.XXX.",
    /* 'D' */ "XXX..:X..X.:X...X:X...X:X...X:X..X.:XXX..",
    /* 'E' */ "XXXXX:X....:X....:XXXX.:X....:X....:XXXXX",
    /* 'F' */ "XXXXX:X....:X....:XXXX.:X....:X....:X....",
    /* 'G' */ ".XXX.:X...X:X....:X.XXX:X...X:X...X:.XXX.",
    /* 'H' */ "X...X:X...X:X...X:XXXXX:X...X:X...X:X...X",
    /* 'I' */ ".XXX.:..X..:..X..:..X..:..X..:..X..:.XXX.",
    /* 'J' */ "..XXX:...X.:...X.:...X.:...X.:X..X.:.XX..",
    /* 'K' */ "X...X:X..X.:X.X..:XX...:X.X..:X..X.:X...X",
    /* 'L' */ "X....:X....:X....:X....:X....:X....:XXXXX",
    /* 'M' */ "X...X:XX.XX:X.X.X:X.X.X:X...X:X...X:X...X",
    /* 'N' */ "X...X:X...X:XX..X:X.X.X:X..XX:X...X:X...X",
    /* 'O' */ ".XXX.:X...X:X...X:X...X:X...X:X...X:.XXX.",
    /* 'P' */ "XXXX.:X...X:X...X:XXXX.:X....:X....:X....",
    /* 'Q' */ ".XXX.:X...X:X...X:X...X:X.X.X:X..X.:.XX.X",
    /* 'R' */ "XXXX.:X...X:X...X:XXXX.:X.X..:X..X.:X...X",
    /* 'S' */ ".XXXX:X....:X....:.XXX.:....X:....X:XXXX.",
    /* 'T' */ "XXXXX:..X..:..X..:..X..:..X..:..X..:..X..",
    /* 'U' */ "X...X:X...X:X...X:X...X:X...X:X...X:.XXX.",
    /* 'V' */ "X...X:X...X:X...X:X...X:X...X:.X.X.:..X..",
    /* 'W' */ "X...X:X...X:X...X:X.X.X:X.X.X:XX.XX:X...X",
    /* 'X' */ "X...X:X...X:.X.X.:..X..:.X.X.:X...X:X...X",
    /* 'Y' */ "X...X:X...X:.X.X.:..X..:..X..:..X..:..X..",
    /* 'Z' */ "XXXXX:....X:...X.:..X..:.X...:X....:XXXXX",
    /* '[' */ ".XXX.:.X...:.X...:.X...:.X...:.X...:.XXX.",
    /* '\\'*/ "X....:X....:.X...:..X..:..X..:...X.:....X",
    /* ']' */ ".XXX.:...X.:...X.:...X.:...X.:...X.:.XXX.",
    /* '^' */ "..X..:.X.X.:X...X:.....:.....:.....:.....",
    /* '_' */ ".....:.....:.....:.....:.....:.....:XXXXX",
};
enum { kGlyphW = 5, kGlyphH = 7, kFirstGlyph = 32, kGlyphCount = (int)(sizeof(kGlyphArt) / sizeof(kGlyphArt[0])) };

static bool glyph_pixel(char c, int col, int row) {
    int code = (unsigned char)c;
    if (code >= 'a' && code <= 'z') code -= 32;
    const int index = code - kFirstGlyph;
    if (index < 0 || index >= kGlyphCount) return false;
    // Six characters per row in the art: five pixels and the separator.
    const char *art = kGlyphArt[Idx(index)];
    return art[Idx(row * (kGlyphW + 1) + col)] == 'X';
}

// --- The image -------------------------------------------------------------

typedef struct Image {
    int width;
    int height;
    unsigned char *rgba;
    double *depth;  // 1/distance; larger is nearer
} Image;

static void image_reset(Image *image, int w, int h, const unsigned char background[3]) {
    image->width = w;
    image->height = h;
    image->rgba = malloc(Idx(w * h * 4) + 1);
    image->depth = malloc((Idx(w * h) + 1) * sizeof *image->depth);
    for (int i = 0; i < w * h; ++i) {
        image->rgba[Idx(i * 4 + 0)] = background[0];
        image->rgba[Idx(i * 4 + 1)] = background[1];
        image->rgba[Idx(i * 4 + 2)] = background[2];
        image->rgba[Idx(i * 4 + 3)] = 255;
        image->depth[Idx(i)] = 0.0;
    }
}

static unsigned char to_byte(double v) {
    // std::clamp: a NaN passes through, to whatever lround makes of it.
    const double clamped = v < 0.0 ? 0.0 : (1.0 < v ? 1.0 : v);
    return (unsigned char)lround(clamped * 255.0);
}

static void plot_blend(Image *image, int x, int y, double r, double g, double b, double alpha) {
    if (x < 0 || y < 0 || x >= image->width || y >= image->height) return;
    const size_t at = Idx((y * image->width + x) * 4);
    for (int c = 0; c < 3; ++c) {
        const double had = (double)image->rgba[at + Idx(c)] / 255.0;
        const double want = c == 0 ? r : (c == 1 ? g : b);
        image->rgba[at + Idx(c)] = to_byte(had * (1.0 - alpha) + want * alpha);
    }
}

static void draw_text(Image *image, int x, int y, int scale, double r, double g, double b, StrView text) {
    int pen = x;
    for (size_t i = 0; i < text.len; ++i) {
        const char c = text.ptr[i];
        for (int row = 0; row < kGlyphH; ++row) {
            for (int col = 0; col < kGlyphW; ++col) {
                if (!glyph_pixel(c, col, row)) continue;
                for (int dy = 0; dy < scale; ++dy) {
                    for (int dx = 0; dx < scale; ++dx) {
                        plot_blend(image, pen + col * scale + dx, y + row * scale + dy, r, g, b, 1.0);
                    }
                }
            }
        }
        pen += (kGlyphW + 1) * scale;
    }
}

static int text_width(StrView text, int scale) { return (int)text.len * (kGlyphW + 1) * scale; }

// A number a legend can carry: three significant figures, and an exponent
// only when one is needed. A stress field's range runs from 0 to 1.7e7
// and a displacement's from 0 to 3e-6, so neither a fixed number of
// decimals nor a plain %g is readable across both. `buffer` holds 64.
static StrView label(double value, char buffer[64]) {
    if (!isfinite(value)) return SV_LIT("--");
    const double magnitude = fabs(value);
    if (magnitude != 0.0 && (magnitude >= 1e5 || magnitude < 1e-3)) {
        snprintf(buffer, 64, "%.3e", value);
    } else {
        snprintf(buffer, 64, "%.4g", value);
    }
    return sv_from_cstr(buffer);
}

// --- Geometry --------------------------------------------------------------

typedef struct Basis {
    CadVec3 eye;
    CadVec3 right;
    CadVec3 up;
    CadVec3 forward;  // from the eye toward the model
    double near_plane;
    double x_scale;
    double y_scale;
} Basis;

static const double kTwoPi = 6.283185307179586;

static CadVec3 normalised(CadVec3 v) {
    const double length = sqrt(cad_v3_dot(v, v));
    if (length <= 0.0) return cad_v3(0.0, 0.0, 1.0);
    return cad_v3(v.x / length, v.y / length, v.z / length);
}

static CadVec3 direction(double pitch, double at_yaw) {
    return cad_v3(cos(pitch) * cos(at_yaw), cos(pitch) * sin(at_yaw), sin(pitch));
}

// The eye `at` along `offset` from the centre, and the frame it looks
// along.
static void place(Basis *basis, const FemMovieView *view, CadVec3 offset, CadVec3 up, double at) {
    basis->eye = cad_v3(view->centre.x + offset.x * at, view->centre.y + offset.y * at, view->centre.z + offset.z * at);
    basis->forward = normalised(cad_v3(view->centre.x - basis->eye.x, view->centre.y - basis->eye.y,
                                       view->centre.z - basis->eye.z));
    CadVec3 chosen = up;
    if (fabs(cad_v3_dot(normalised(chosen), basis->forward)) > 0.999) chosen = cad_v3(0.0, 1.0, 0.0);
    basis->right = normalised(cad_v3_cross(basis->forward, chosen));
    basis->up = normalised(cad_v3_cross(basis->right, basis->forward));
}

static Basis build_basis(const FemMovieView *view, const FemMovieOptions *options, double turn, int width,
                         int height) {
    Basis basis = {{0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, 1e-3, 1.0, 1.0};
    const double pitch = options->camera.pitch;
    const double yaw = options->camera.yaw + turn;
    const CadVec3 offset = direction(pitch, yaw);
    const double half_y = options->camera.fov_y * 0.5;
    const double aspect = (double)width / (double)height;
    const double half_x = atan(tan(half_y) * aspect);
    const double half = dmin(half_x, half_y);
    double distance = options->camera.distance;
    const bool fitting = distance <= 0.0;
    if (fitting) distance = view->radius / dmax(1e-9, sin(half)) * 1.15;

    const CadVec3 up = options->camera.up;
    basis.y_scale = 1.0 / tan(half_y);
    basis.x_scale = basis.y_scale * (double)height / (double)width;
    if (fitting) {
        // The bounding sphere is a starting guess; the box is the shape.
        // Project its eight corners, see how much of the frame they
        // actually use, and move in until they use most of it. Perspective
        // makes that non-linear, so it is iterated rather than solved --
        // three passes settle it to well under a pixel.
        //
        // AND THE SAME DISTANCE FOR EVERY FRAME OF AN ORBIT. A fit done
        // per frame zooms in as the part turns edge on and out again as
        // it comes broadside -- for a ten-to-one beam that is a factor of
        // several, and the film is then a part breathing rather than
        // turning. When the camera is going to orbit, the fit is the
        // worst case over the whole circle, evaluated once.
        const int samples = options->camera.orbit ? 24 : 1;
        double fitted = 0.0;
        for (int sample = 0; sample < samples; ++sample) {
            const double at_yaw = options->camera.yaw + kTwoPi * (double)sample / samples;
            const CadVec3 where = samples == 1 ? offset : direction(pitch, at_yaw);
            double trial = distance;
            for (int pass = 0; pass < 3; ++pass) {
                const CadVec3 eye = cad_v3(view->centre.x + where.x * trial, view->centre.y + where.y * trial,
                                           view->centre.z + where.z * trial);
                const CadVec3 forward =
                    normalised(cad_v3(view->centre.x - eye.x, view->centre.y - eye.y, view->centre.z - eye.z));
                CadVec3 chosen = up;
                if (fabs(cad_v3_dot(normalised(chosen), forward)) > 0.999) chosen = cad_v3(0.0, 1.0, 0.0);
                const CadVec3 right = normalised(cad_v3_cross(forward, chosen));
                const CadVec3 over = normalised(cad_v3_cross(right, forward));
                double worst = 0.0;
                for (int corner = 0; corner < 8; ++corner) {
                    const CadVec3 p = cad_v3((corner & 1) != 0 ? view->high.x : view->low.x,
                                             (corner & 2) != 0 ? view->high.y : view->low.y,
                                             (corner & 4) != 0 ? view->high.z : view->low.z);
                    const CadVec3 rel = cad_v3(p.x - eye.x, p.y - eye.y, p.z - eye.z);
                    const double depth = dmax(1e-9, cad_v3_dot(rel, forward));
                    worst = dmax(worst, fabs(cad_v3_dot(rel, right) * basis.x_scale / depth));
                    worst = dmax(worst, fabs(cad_v3_dot(rel, over) * basis.y_scale / depth));
                }
                if (!(worst > 0.0)) break;
                // 0.84 rather than 1.0: room for the deformed shape,
                // which is bigger than the box this was fitted to, and
                // for the legend.
                trial *= worst / 0.84;
            }
            fitted = dmax(fitted, trial);
        }
        distance = fitted;
    }
    place(&basis, view, offset, up, distance);
    basis.near_plane = dmax(1e-9, view->radius * 1e-3);
    return basis;
}

// A vertex on its way to the screen: the camera-space position, the lit
// colour, and (once projected) where it lands.
typedef struct Vertex {
    double cx, cy, cz;  // camera space, cz forward and positive
    double r, g, b;
    double sx, sy, inv;
} Vertex;

static Vertex lerp(const Vertex *a, const Vertex *b, double t) {
    Vertex v;
    memset(&v, 0, sizeof v);
    v.cx = a->cx + (b->cx - a->cx) * t;
    v.cy = a->cy + (b->cy - a->cy) * t;
    v.cz = a->cz + (b->cz - a->cz) * t;
    v.r = a->r + (b->r - a->r) * t;
    v.g = a->g + (b->g - a->g) * t;
    v.b = a->b + (b->b - a->b) * t;
    return v;
}

static void project(Vertex *v, const Basis *basis, int width, int height) {
    v->inv = 1.0 / dmax(basis->near_plane, v->cz);
    const double ndc_x = v->cx * basis->x_scale * v->inv;
    const double ndc_y = v->cy * basis->y_scale * v->inv;
    v->sx = (0.5 + 0.5 * ndc_x) * (double)width;
    v->sy = (0.5 - 0.5 * ndc_y) * (double)height;
}

static double edge_function(double ax, double ay, double bx, double by, double px, double py) {
    return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
}

// std::min / std::max over three, as their initializer-list forms: the
// first of the smallest (largest).
static double min3(double a, double b, double c) { return dmin(dmin(a, b), c); }
static double max3(double a, double b, double c) { return dmax(dmax(a, b), c); }

static void fill_triangle(Image *image, const Vertex *a, const Vertex *b, const Vertex *c) {
    const double area = edge_function(a->sx, a->sy, b->sx, b->sy, c->sx, c->sy);
    if (fabs(area) < 1e-12) return;
    const int min_x = imax(0, to_int(floor(min3(a->sx, b->sx, c->sx))));
    const int max_x = imin(image->width - 1, to_int(ceil(max3(a->sx, b->sx, c->sx))));
    const int min_y = imax(0, to_int(floor(min3(a->sy, b->sy, c->sy))));
    const int max_y = imin(image->height - 1, to_int(ceil(max3(a->sy, b->sy, c->sy))));
    for (int y = min_y; y <= max_y; ++y) {
        for (int x = min_x; x <= max_x; ++x) {
            const double px = (double)x + 0.5;
            const double py = (double)y + 0.5;
            double wa = edge_function(b->sx, b->sy, c->sx, c->sy, px, py) / area;
            double wb = edge_function(c->sx, c->sy, a->sx, a->sy, px, py) / area;
            double wc = 1.0 - wa - wb;
            if (wa < 0.0 || wb < 0.0 || wc < 0.0) continue;
            // PERSPECTIVE-CORRECT, which matters here rather than being
            // pedantry: a benchmark part is routinely a long thin strip
            // seen at a shallow angle, and screen-linear interpolation
            // puts its colour bands visibly in the wrong place.
            const double inv = wa * a->inv + wb * b->inv + wc * c->inv;
            if (inv <= 0.0) continue;
            const size_t at = Idx(y * image->width + x);
            if (inv <= image->depth[at]) continue;
            image->depth[at] = inv;
            const double r = (wa * a->r * a->inv + wb * b->r * b->inv + wc * c->r * c->inv) / inv;
            const double g = (wa * a->g * a->inv + wb * b->g * b->inv + wc * c->g * c->inv) / inv;
            const double bl = (wa * a->b * a->inv + wb * b->b * b->inv + wc * c->b * c->inv) / inv;
            image->rgba[at * 4 + 0] = to_byte(r);
            image->rgba[at * 4 + 1] = to_byte(g);
            image->rgba[at * 4 + 2] = to_byte(bl);
        }
    }
}

static Vertex at_plane(const Basis *basis, const Vertex *near_side, const Vertex *far_side) {
    const double t = (basis->near_plane - far_side->cz) / (near_side->cz - far_side->cz);
    return lerp(far_side, near_side, t);
}

static void emit(Image *image, const Basis *basis, Vertex p, Vertex q, Vertex r) {
    project(&p, basis, image->width, image->height);
    project(&q, basis, image->width, image->height);
    project(&r, basis, image->width, image->height);
    fill_triangle(image, &p, &q, &r);
}

// Clips a triangle to the near plane and draws whatever survives. Between
// zero and two triangles come out, which is why this is a routine rather
// than a test at the top of fill_triangle.
static void draw_clipped(Image *image, const Basis *basis, Vertex a, Vertex b, Vertex c) {
    Vertex in[3];
    Vertex out[3];
    int in_count = 0;
    int out_count = 0;
    const Vertex source[3] = {a, b, c};
    for (int i = 0; i < 3; ++i) {
        if (source[i].cz >= basis->near_plane) {
            in[in_count++] = source[i];
        } else {
            out[out_count++] = source[i];
        }
    }
    if (in_count == 3) {
        emit(image, basis, a, b, c);
    } else if (in_count == 2) {
        const Vertex p = at_plane(basis, &in[0], &out[0]);
        const Vertex q = at_plane(basis, &in[1], &out[0]);
        emit(image, basis, in[0], in[1], q);
        emit(image, basis, in[0], q, p);
    } else if (in_count == 1) {
        emit(image, basis, in[0], at_plane(basis, &in[0], &out[0]), at_plane(basis, &in[0], &out[1]));
    }
}

static void draw_line(Image *image, const Basis *basis, Vertex a, Vertex b, double r, double g, double bl,
                      double alpha) {
    if (a.cz < basis->near_plane && b.cz < basis->near_plane) return;
    if (a.cz < basis->near_plane) {
        a = lerp(&a, &b, (basis->near_plane - a.cz) / (b.cz - a.cz));
    } else if (b.cz < basis->near_plane) {
        b = lerp(&b, &a, (basis->near_plane - b.cz) / (a.cz - b.cz));
    }
    project(&a, basis, image->width, image->height);
    project(&b, basis, image->width, image->height);
    const double dx = b.sx - a.sx;
    const double dy = b.sy - a.sy;
    const int steps = imax(1, to_int(ceil(dmax(fabs(dx), fabs(dy)))));
    if (steps > 8 * (image->width + image->height)) return;
    for (int i = 0; i <= steps; ++i) {
        const double t = (double)i / (double)steps;
        const int x = (int)lround(a.sx + dx * t);
        const int y = (int)lround(a.sy + dy * t);
        if (x < 0 || y < 0 || x >= image->width || y >= image->height) continue;
        const double inv = a.inv + (b.inv - a.inv) * t;
        const size_t at = Idx(y * image->width + x);
        // A LINE TRACING A SURFACE IS EXACTLY AS FAR AWAY AS THE SURFACE,
        // so an honest depth test makes it flicker in and out along its
        // own length. The bias lets it win the tie without letting it
        // show through the solid in front of it.
        if (inv * 1.002 <= image->depth[at]) continue;
        plot_blend(image, x, y, r, g, bl, alpha);
    }
}

// The box filter back down to the output size: a new buffer of
// (width/factor) x (height/factor) pixels, or a copy when there is
// nothing to do.
static unsigned char *downsample(const unsigned char *pixels, int width, int height, int factor) {
    if (factor <= 1) {
        unsigned char *copy = malloc(Idx(width * height * 4) + 1);
        memcpy(copy, pixels, Idx(width * height * 4));
        return copy;
    }
    const int out_w = width / factor;
    const int out_h = height / factor;
    unsigned char *out = malloc(Idx(out_w * out_h * 4) + 1);
    const double count = (double)(factor * factor);
    for (int y = 0; y < out_h; ++y) {
        for (int x = 0; x < out_w; ++x) {
            double sum[4] = {0, 0, 0, 0};
            for (int dy = 0; dy < factor; ++dy) {
                for (int dx = 0; dx < factor; ++dx) {
                    const size_t at = Idx(((y * factor + dy) * width + x * factor + dx) * 4);
                    for (int c = 0; c < 4; ++c) sum[c] += (double)pixels[at + Idx(c)];
                }
            }
            const size_t to = Idx((y * out_w + x) * 4);
            for (int c = 0; c < 4; ++c) out[to + Idx(c)] = (unsigned char)lround(sum[c] / count);
        }
    }
    return out;
}

static void draw_legend(Image *image, const FemMovieOptions *options, double low, double high) {
    const int scale = imax(1, image->height / 260);
    const int margin = 8 * scale;
    const int bar_w = 10 * scale;
    const int bar_h = image->height / 3;
    const int bar_x = image->width - margin - bar_w;
    const int bar_y = (image->height - bar_h) / 2;
    for (int y = 0; y < bar_h; ++y) {
        const double t = 1.0 - (double)y / (double)imax(1, bar_h - 1);
        unsigned char rgba[4];
        fem_map_color(options->render.color_map, t, rgba);
        for (int x = 0; x < bar_w; ++x) {
            plot_blend(image, bar_x + x, bar_y + y, (double)rgba[0] / 255.0, (double)rgba[1] / 255.0,
                       (double)rgba[2] / 255.0, 1.0);
        }
    }
    char top_buffer[64];
    char bottom_buffer[64];
    const StrView top = label(high, top_buffer);
    const StrView bottom = label(low, bottom_buffer);
    draw_text(image, bar_x - margin / 2 - text_width(top, scale), bar_y, scale, 0.92, 0.92, 0.92, top);
    draw_text(image, bar_x - margin / 2 - text_width(bottom, scale), bar_y + bar_h - kGlyphH * scale, scale, 0.92,
              0.92, 0.92, bottom);
    if (options->units.len != 0) {
        draw_text(image, bar_x - margin / 2 - text_width(options->units, scale), bar_y + bar_h + 3 * scale, scale,
                  0.72, 0.74, 0.78, options->units);
    }
    if (options->caption.len != 0) {
        draw_text(image, margin, margin, scale, 0.94, 0.94, 0.94, options->caption);
    }
}

// A field's own range over every frame, which is what the colour bar has
// to be fixed to.
static void range_over(const CadDoubles *values, size_t count, double *low, double *high) {
    *low = 0.0;
    *high = 0.0;
    bool any = false;
    for (size_t f = 0; f < count; ++f) {
        for (size_t i = 0; i < values[f].len; ++i) {
            const double v = values[f].items[i];
            if (!isfinite(v)) continue;
            if (!any) {
                *low = v;
                *high = v;
                any = true;
                continue;
            }
            *low = dmin(*low, v);
            *high = dmax(*high, v);
        }
    }
    if (!any || *high <= *low) *high = *low + 1.0;
}

FemMovieView fem_fit_view(const FemAnalysisModel *model) {
    FemMovieView view = FEM_MOVIE_VIEW_INIT;
    if (model->nodes.len == 0) return view;
    CadVec3 low = model->nodes.items[0];
    CadVec3 high = low;
    for (size_t i = 0; i < model->nodes.len; ++i) {
        const CadVec3 p = model->nodes.items[i];
        low.x = dmin(low.x, p.x);
        low.y = dmin(low.y, p.y);
        low.z = dmin(low.z, p.z);
        high.x = dmax(high.x, p.x);
        high.y = dmax(high.y, p.y);
        high.z = dmax(high.z, p.z);
    }
    view.low = low;
    view.high = high;
    view.centre = cad_v3((low.x + high.x) * 0.5, (low.y + high.y) * 0.5, (low.z + high.z) * 0.5);
    const double dx = high.x - low.x;
    const double dy = high.y - low.y;
    const double dz = high.z - low.z;
    view.radius = 0.5 * sqrt(dx * dx + dy * dy + dz * dz);
    if (view.radius <= 0.0) view.radius = 1.0;
    return view;
}

// --- One frame ---------------------------------------------------------------
//
// Everything below is one routine; the two public entry points are thin
// wrappers over it, so a scene and a single-result film cannot drift
// apart in how they are drawn.

typedef struct Frame {
    const Basis *basis;
    CadVec3 fill;
} Frame;

static Vertex to_camera(const Basis *basis, double x, double y, double z) {
    const CadVec3 rel = cad_v3(x - basis->eye.x, y - basis->eye.y, z - basis->eye.z);
    Vertex v;
    memset(&v, 0, sizeof v);
    v.cx = cad_v3_dot(rel, basis->right);
    v.cy = cad_v3_dot(rel, basis->up);
    v.cz = cad_v3_dot(rel, basis->forward);
    return v;
}

// TWO-SIDED LIGHTING, deliberately. A cut-away or a section presents
// faces whose outward normal points away from the eye, and a one-sided
// term paints every one of them black -- which reads as a hole in the
// part rather than as the inside of it.
static void shade(const Basis *basis, Vertex *v, double nx, double ny, double nz, double r, double g, double b) {
    const CadVec3 normal = normalised(cad_v3(nx, ny, nz));
    const double key = fabs(cad_v3_dot(normal, basis->forward));
    const CadVec3 fill = normalised(
        cad_v3(basis->right.x + basis->up.x, basis->right.y + basis->up.y, basis->right.z + basis->up.z));
    const double side = fabs(cad_v3_dot(normal, fill));
    const double light = 0.34 + 0.52 * key + 0.20 * side;
    v->r = r * light;
    v->g = g * light;
    v->b = b * light;
}

static Vertex vertex_of(const Basis *basis, const FemRenderMesh *m, unsigned int i) {
    const size_t at = Idx((int)i);
    Vertex v = to_camera(basis, (double)m->positions.items[at * 3 + 0], (double)m->positions.items[at * 3 + 1],
                         (double)m->positions.items[at * 3 + 2]);
    double nx = 0.0, ny = 0.0, nz = 1.0;
    if (m->normals.len >= (at + 1) * 3) {
        nx = (double)m->normals.items[at * 3 + 0];
        ny = (double)m->normals.items[at * 3 + 1];
        nz = (double)m->normals.items[at * 3 + 2];
    }
    double r = 0.7, g = 0.7, b = 0.7;
    if (m->colors.len >= (at + 1) * 4) {
        r = (double)m->colors.items[at * 4 + 0] / 255.0;
        g = (double)m->colors.items[at * 4 + 1] / 255.0;
        b = (double)m->colors.items[at * 4 + 2] / 255.0;
    }
    shade(basis, &v, nx, ny, nz, r, g, b);
    return v;
}

typedef struct Edge {
    unsigned int u, v;
} Edge;

typedef struct Edges {
    Edge *items;
    size_t len, cap;
} Edges;

static int cmp_edge(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const Edge *x = a, *y = b;
    if (x->u != y->u) return x->u < y->u ? -1 : 1;
    if (x->v != y->v) return x->v < y->v ? -1 : 1;
    return 0;
}

// A LINE PER TRIANGLE EDGE, ONCE. Every interior edge of a closed surface
// belongs to two triangles, so drawing them per triangle draws each one
// twice -- twice the work, and, because the lines are blended rather than
// opaque, twice the darkness on the shared ones and not on the
// silhouette, which reads as a mesh with random heavy lines in it.
static Edges unique_edges(const FemRenderMesh *m) {
    Edges edges = {NULL, 0, 0};
    array_reserve(&edges, m->indices.len);
    for (size_t t = 0; t + 2 < m->indices.len; t += 3) {
        for (int e = 0; e < 3; ++e) {
            unsigned int u = m->indices.items[t + Idx(e)];
            unsigned int v = m->indices.items[t + Idx((e + 1) % 3)];
            if (u > v) {
                const unsigned int s = u;
                u = v;
                v = s;
            }
            const Edge edge = {u, v};
            array_push(&edges, edge);
        }
    }
    // Equal edges are indistinguishable, so the sort's order among them
    // cannot matter.
    sort_like_std(edges.items, edges.len, sizeof(Edge), cmp_edge, NULL);
    size_t kept = 0;
    for (size_t i = 0; i < edges.len; ++i) {
        if (kept == 0 || cmp_edge(&edges.items[kept - 1], &edges.items[i], NULL) != 0) {
            edges.items[kept++] = edges.items[i];
        }
    }
    edges.len = kept;
    return edges;
}

static void set_error(Str *error, const char *message) {
    if (error != NULL) str_set(error, sv_from_cstr(message));
}

static bool render_many(const FemRenderMesh *const *meshes, size_t mesh_count, const FemRenderMesh *ghost,
                        const FemAnnotation *labels, size_t label_count, const FemMovieView *view,
                        const FemMovieOptions *options, double turn, double frame_min, double frame_max,
                        FemBytes *out, Str *error) {
    if (out == NULL) {
        set_error(error, "RenderFrame needs somewhere to put the pixels");
        return false;
    }
    const int supersample = options->supersample < 1 ? 1 : (4 < options->supersample ? 4 : options->supersample);
    const int width = options->width * supersample;
    const int height = options->height * supersample;
    if (options->width <= 0 || options->height <= 0) {
        set_error(error, "a frame needs a positive width and height");
        return false;
    }
    Image image;
    image_reset(&image, width, height, options->background);
    const Basis basis = build_basis(view, options, turn, width, height);

    // AND ONLY WHEN THERE IS ROOM FOR THEM. A mesh drawn at fewer than
    // about a dozen pixels per edge is not a mesh any more, it is a grey
    // wash over the contour plot -- and the contour plot is the thing
    // being looked at. The threshold is in pixels rather than elements so
    // that asking for a larger frame gets the mesh back rather than
    // needing a second setting changed to match.
    const int room = image.width * image.height / (supersample * supersample) / 150;

    // The ghost first, so the solid can hide the parts of it that are
    // behind the part rather than the other way round.
    if (ghost != NULL && options->ghost_undeformed) {
        Edges edges = unique_edges(ghost);
        if ((int)edges.len <= room) {
            for (size_t i = 0; i < edges.len; ++i) {
                draw_line(&image, &basis, vertex_of(&basis, ghost, edges.items[i].u),
                          vertex_of(&basis, ghost, edges.items[i].v), 0.38, 0.40, 0.45, 0.32);
            }
        }
        array_free(&edges);
    }

    // The solids of every mesh first, then the lines of every mesh, and
    // not mesh by mesh: a line belonging to the first item has to be
    // hidden by the solid of the second, and drawing each item complete
    // in turn would let the first item's wireframe show through
    // everything drawn after it.
    for (size_t k = 0; k < mesh_count; ++k) {
        const FemRenderMesh *m = meshes[k];
        for (size_t t = 0; t + 2 < m->indices.len; t += 3) {
            draw_clipped(&image, &basis, vertex_of(&basis, m, m->indices.items[t + 0]),
                         vertex_of(&basis, m, m->indices.items[t + 1]), vertex_of(&basis, m, m->indices.items[t + 2]));
        }
    }
    if (options->mesh_lines) {
        int total = 0;
        Edges *per_mesh = malloc((mesh_count + 1) * sizeof *per_mesh);
        for (size_t k = 0; k < mesh_count; ++k) {
            per_mesh[k] = unique_edges(meshes[k]);
            total += (int)per_mesh[k].len;
        }
        // Counted over the whole scene, not per item: ten items of a
        // hundred edges each is a thousand edges on the screen however
        // few any one of them has.
        if (total <= room) {
            for (size_t k = 0; k < mesh_count; ++k) {
                for (size_t i = 0; i < per_mesh[k].len; ++i) {
                    draw_line(&image, &basis, vertex_of(&basis, meshes[k], per_mesh[k].items[i].u),
                              vertex_of(&basis, meshes[k], per_mesh[k].items[i].v), 0.08, 0.09, 0.11, 0.5);
                }
            }
        }
        for (size_t k = 0; k < mesh_count; ++k) array_free(&per_mesh[k]);
        free(per_mesh);
    }
    for (size_t k = 0; k < mesh_count; ++k) {
        const FemRenderMesh *m = meshes[k];
        for (size_t l = 0; l + 1 < m->line_indices.len; l += 2) {
            const Vertex a = vertex_of(&basis, m, m->line_indices.items[l + 0]);
            const Vertex b = vertex_of(&basis, m, m->line_indices.items[l + 1]);
            draw_line(&image, &basis, a, b, a.r, a.g, a.b, 1.0);
        }
    }

    unsigned char *pixels = downsample(image.rgba, width, height, supersample);
    free(image.rgba);
    free(image.depth);
    // The legend is drawn *after* the downsample, at the output
    // resolution, because supersampled text is blurred text -- and a
    // number that cannot be read is worse than no number.
    Image final_image = {options->width, options->height, pixels, NULL};
    // A LABEL IS DRAWN AT THE OUTPUT RESOLUTION AND DEPTH-TESTED AGAINST
    // NOTHING. It is an annotation, not geometry: hiding it behind the
    // part it names would defeat the only thing it is for. What it does
    // respect is the camera -- a label behind the eye is not drawn at
    // all, and one outside the frame is clipped by the plotting.
    for (size_t k = 0; k < label_count; ++k) {
        const FemAnnotation *note = &labels[k];
        Vertex v = to_camera(&basis, note->at.x, note->at.y, note->at.z);
        if (v.cz < basis.near_plane) continue;
        project(&v, &basis, width, height);
        const int scale = imax(1, options->height / 260);
        const int x = (int)lround(v.sx / supersample) + 5 * scale;
        const int y = (int)lround(v.sy / supersample) - kGlyphH * scale / 2;
        const double r = (double)note->color[0] / 255.0;
        const double g = (double)note->color[1] / 255.0;
        const double b = (double)note->color[2] / 255.0;
        // A tick at the point itself, so the text is tied to somewhere
        // rather than floating near it.
        for (int d = -2 * scale; d <= 2 * scale; ++d) {
            plot_blend(&final_image, (int)lround(v.sx / supersample) + d, (int)lround(v.sy / supersample), r, g, b,
                       0.9);
        }
        draw_text(&final_image, x, y, scale, r, g, b, note->text);
    }
    if (options->legend) draw_legend(&final_image, options, frame_min, frame_max);
    array_free(out);
    out->items = final_image.rgba;
    out->len = Idx(options->width * options->height * 4);
    out->cap = out->len + 1;
    return true;
}

bool fem_render_scene(const FemRenderMesh *const *meshes, size_t mesh_count, const FemAnnotation *labels,
                      size_t label_count, const FemMovieView *view, const FemMovieOptions *options, double turn,
                      double frame_min, double frame_max, FemBytes *out, Str *error) {
    const FemRenderMesh **solids = malloc((mesh_count + 1) * sizeof *solids);
    size_t count = 0;
    for (size_t i = 0; i < mesh_count; ++i) {
        if (meshes[i] != NULL) solids[count++] = meshes[i];
    }
    const bool ok = render_many(solids, count, NULL, labels, label_count, view, options, turn, frame_min, frame_max,
                                out, error);
    free((void *)solids);
    return ok;
}

bool fem_render_frame(const FemRenderMesh *mesh, const FemRenderMesh *ghost, const FemMovieView *view,
                      const FemMovieOptions *options, double turn, double frame_min, double frame_max, FemBytes *out,
                      Str *error) {
    const FemRenderMesh *const one[1] = {mesh};
    return render_many(one, 1, ghost, NULL, 0, view, options, turn, frame_min, frame_max, out, error);
}

// Builds the drawable surface for one frame.
static bool build_frame_mesh(const FemAnalysisModel *model, const CadVec3s *displacement, const CadDoubles *values,
                             const FemMovieOptions *options, double scale, FemRenderMesh *out, Str *error) {
    FemRenderOptions render = options->render;
    // The displacement scale is settled once over the whole film and
    // passed in, for the same reason the camera is.
    render.auto_scale = false;
    render.displacement_scale = scale;
    return fem_render_surface(model, displacement->items, displacement->len, values->items, values->len, &render, out,
                              error);
}

bool fem_write_movie(const FemAnalysisModel *model, const CadVec3s *displacement, size_t frame_count,
                     const CadDoubles *values, size_t value_count, const FemMovieOptions *options, StrView path,
                     FemMovieReport *out, Str *error) {
    if (frame_count == 0) {
        set_error(error, "a film needs at least one frame");
        return false;
    }
    if (value_count != frame_count && value_count != 1) {
        set_error(error, "a film wants one field per frame, or one field for all of them");
        return false;
    }
    if (options->fps <= 0) {
        set_error(error, "a film needs a positive frame rate");
        return false;
    }
    // The renderers write their errors unconditionally; with nowhere to
    // put one, it goes here and is dropped.
    Str scratch = STR_INIT;
    Str *render_error = error != NULL ? error : &scratch;

    // ONE DISPLACEMENT SCALE FOR THE WHOLE FILM. fem_render_surface's own
    // auto-scale makes the largest displacement a fixed fraction of the
    // model -- per call. Applied per frame that normalises every frame to
    // the same size, so a mode shape swinging from one extreme to the
    // other through zero would be drawn at full amplitude throughout and
    // the animation would show nothing moving at all. The scale is
    // therefore fixed here, from the largest displacement anywhere in the
    // film.
    double peak = 0.0;
    for (size_t f = 0; f < frame_count; ++f) {
        for (size_t i = 0; i < displacement[f].len; ++i) {
            const CadVec3 u = displacement[f].items[i];
            peak = dmax(peak, sqrt(cad_v3_dot(u, u)));
        }
    }
    const FemMovieView view = fem_fit_view(model);
    double scale = 1.0;
    if (options->render.auto_scale) {
        scale = peak > 0.0 ? options->render.auto_scale_fraction * view.radius * 2.0 / peak : 1.0;
    } else {
        scale = options->render.displacement_scale;
    }

    double low = 0.0;
    double high = 0.0;
    range_over(values, value_count, &low, &high);
    if (!options->render.auto_range) {
        low = options->render.range_min;
        high = options->render.range_max;
    }
    FemMovieOptions fixed = *options;
    fixed.render.auto_range = false;
    fixed.render.range_min = low;
    fixed.render.range_max = high;

    bool ok = false;
    FemRenderMesh ghost;
    fem_render_mesh_init(&ghost);
    FemRenderMesh frame;
    fem_render_mesh_init(&frame);
    FemBytes pixels = {NULL, 0, 0};
    StrView *jpeg_frames = malloc((frame_count + 1) * sizeof *jpeg_frames);
    Str *encoded_frames = calloc(frame_count + 1, sizeof *encoded_frames);
    size_t encoded_count = 0;
    Str path_z = str_from(path);
    Str mov_error = STR_INIT;

    if (options->ghost_undeformed) {
        FemRenderOptions rest = fixed.render;
        rest.undeformed = true;
        rest.auto_scale = false;
        rest.displacement_scale = 0.0;
        if (!fem_render_surface(model, displacement[0].items, displacement[0].len, values[0].items, values[0].len,
                                &rest, &ghost, render_error)) {
            goto done;
        }
    }

    for (size_t f = 0; f < frame_count; ++f) {
        const CadDoubles *field = value_count == 1 ? &values[0] : &values[f];
        if (!build_frame_mesh(model, &displacement[f], field, &fixed, scale, &frame, render_error)) goto done;
        const double turn = options->camera.orbit ? 6.283185307179586 * (double)f / (double)frame_count : 0.0;
        if (!fem_render_frame(&frame, options->ghost_undeformed ? &ghost : NULL, &view, &fixed, turn, low, high,
                              &pixels, render_error)) {
            goto done;
        }
        Str *encoded = &encoded_frames[encoded_count];
        jpeg_encode(options->width, options->height, 4, pixels.items, options->width * 4, options->quality, encoded);
        if (encoded->len == 0) {
            set_error(error, "a frame could not be encoded as JPEG");
            goto done;
        }
        jpeg_frames[encoded_count++] = str_view(encoded);
    }

    if (!mov_write_file(str_cstr(&path_z), options->width, options->height, options->fps, 1, jpeg_frames,
                        encoded_count, &mov_error)) {
        if (error != NULL) {
            if (mov_error.len == 0) {
                str_set(error, sv_from_cstr("the film could not be written"));
            } else {
                str_set(error, str_view(&mov_error));
            }
        }
        goto done;
    }
    if (out != NULL) {
        out->frames = (int)encoded_count;
        out->width = options->width;
        out->height = options->height;
        out->seconds = (double)encoded_count / (double)options->fps;
        out->field_min = low;
        out->field_max = high;
        out->displacement_scale = scale;
        long long bytes = 0;
        for (size_t i = 0; i < encoded_count; ++i) bytes += (long long)encoded_frames[i].len;
        out->bytes = bytes;
    }
    ok = true;

done:
    fem_render_mesh_free(&ghost);
    fem_render_mesh_free(&frame);
    array_free(&pixels);
    for (size_t i = 0; i <= frame_count; ++i) str_free(&encoded_frames[i]);
    free(encoded_frames);
    free(jpeg_frames);
    str_free(&path_z);
    str_free(&mov_error);
    str_free(&scratch);
    return ok;
}

bool fem_write_still(const FemAnalysisModel *model, const CadVec3 *displacement, size_t displacement_count,
                     const double *values, size_t value_count, const FemMovieOptions *options, StrView path,
                     FemMovieReport *out, Str *error) {
    Str scratch = STR_INIT;
    Str *render_error = error != NULL ? error : &scratch;
    const FemMovieView view = fem_fit_view(model);
    bool ok = false;
    FemRenderMesh mesh;
    fem_render_mesh_init(&mesh);
    FemRenderMesh ghost;
    fem_render_mesh_init(&ghost);
    FemBytes pixels = {NULL, 0, 0};
    Str encoded = STR_INIT;
    Str path_z = str_from(path);
    FemRenderOptions render = options->render;
    if (render.auto_scale) {
        double peak = 0.0;
        for (size_t i = 0; i < displacement_count; ++i) {
            peak = dmax(peak, sqrt(cad_v3_dot(displacement[i], displacement[i])));
        }
        render.auto_scale = false;
        render.displacement_scale = peak > 0.0 ? render.auto_scale_fraction * view.radius * 2.0 / peak : 1.0;
    }
    if (!fem_render_surface(model, displacement, displacement_count, values, value_count, &render, &mesh,
                            render_error)) {
        goto done;
    }
    if (options->ghost_undeformed) {
        FemRenderOptions rest = render;
        rest.undeformed = true;
        rest.displacement_scale = 0.0;
        if (!fem_render_surface(model, displacement, displacement_count, values, value_count, &rest, &ghost,
                                render_error)) {
            goto done;
        }
    }
    if (!fem_render_frame(&mesh, options->ghost_undeformed ? &ghost : NULL, &view, options, 0.0, mesh.field_min,
                          mesh.field_max, &pixels, render_error)) {
        goto done;
    }
    png_encode(options->width, options->height, 4, pixels.items, options->width * 4, &encoded);
    if (encoded.len == 0) {
        set_error(error, "the still could not be encoded as PNG");
        goto done;
    }
    FILE *file = fopen(str_cstr(&path_z), "wb");
    if (file == NULL) {
        if (error != NULL) {
            str_set(error, sv_from_cstr("could not write '"));
            str_append(error, path);
            str_append_cstr(error, "'");
        }
        goto done;
    }
    const size_t written = fwrite(encoded.ptr, 1, encoded.len, file);
    fclose(file);
    if (written != encoded.len) {
        set_error(error, "the still was not fully written");
        goto done;
    }
    if (out != NULL) {
        out->frames = 1;
        out->width = options->width;
        out->height = options->height;
        out->field_min = mesh.field_min;
        out->field_max = mesh.field_max;
        out->displacement_scale = mesh.scale_used;
        out->bytes = (long long)encoded.len;
    }
    ok = true;

done:
    fem_render_mesh_free(&mesh);
    fem_render_mesh_free(&ghost);
    array_free(&pixels);
    str_free(&encoded);
    str_free(&path_z);
    str_free(&scratch);
    return ok;
}
