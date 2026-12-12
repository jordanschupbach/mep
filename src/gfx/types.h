#ifndef MEP_GFX_TYPES_H
#define MEP_GFX_TYPES_H

// Stage A of the raylib removal: mep's own render/platform/input value
// types, deliberately shaped identically (same field names, same layout)
// to the raylib types they replace at every include site in main.cpp,
// editor.cpp, lua_env.cpp and model3d_doc.cpp. That's not accidental
// raylib-flavor -- it's what makes retargeting ~2000 existing call sites
// in those files a mechanical rename instead of a redesign, and it costs
// nothing going into Stage B: raylib's own Font/Mesh/Texture shapes are
// themselves just "what a stb_truetype atlas / GL buffer / GL texture
// naturally look like", so the in-house backend fills these same fields
// from its own gfx::tt (see gfx/truetype.h)/OpenGL calls instead of
// raylib's.
//
// Nothing in this header (or anywhere else in the project, as of Stage
// B10) includes raylib.h -- gfx/backend_native.cpp and its siblings are
// hand-rolled GLFW/OpenGL/ALSA, no raylib or miniaudio left to wrap
// (see MINIAUDIO_REMOVAL_PLAN.md for the latter).
//
// C structs (GfxVector2, GfxColor, ...) shared by both languages; C++
// sees them as gfx::Vector2 etc. through the shim at the bottom, with
// its default member initializers kept (base/defaults.h MEP_DEFAULT).

#include <stdbool.h>
#include <stddef.h>

#include "base/defaults.h"

#ifdef __cplusplus
// The enum-class-typed fields stay gfx:: enum classes for C++ (same int
// representation and values as the C enums C code sees; checked below).
namespace gfx {
enum class CameraProjection : int { Perspective, Orthographic };
enum class LightType : int { Directional, Point };
}  // namespace gfx
#define MEP_ENUM_FIELD(cxx, c) gfx::cxx
#else
#define MEP_ENUM_FIELD(cxx, c) c
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GfxTextureFilter { GFX_TEXTURE_FILTER_POINT, GFX_TEXTURE_FILTER_BILINEAR } GfxTextureFilter;
typedef enum GfxCameraProjection { GFX_CAMERA_PROJECTION_PERSPECTIVE, GFX_CAMERA_PROJECTION_ORTHOGRAPHIC } GfxCameraProjection;
typedef enum GfxLightType { GFX_LIGHT_TYPE_DIRECTIONAL, GFX_LIGHT_TYPE_POINT } GfxLightType;
typedef struct GfxVector2 {
    float x MEP_DEFAULT(0.0f);
    float y MEP_DEFAULT(0.0f);
} GfxVector2;

typedef struct GfxVector3 {
    float x MEP_DEFAULT(0.0f);
    float y MEP_DEFAULT(0.0f);
    float z MEP_DEFAULT(0.0f);
} GfxVector3;

typedef struct GfxRectangle {
    float x MEP_DEFAULT(0.0f);
    float y MEP_DEFAULT(0.0f);
    float width MEP_DEFAULT(0.0f);
    float height MEP_DEFAULT(0.0f);
} GfxRectangle;

typedef struct GfxColor {
    unsigned char r MEP_DEFAULT(0);
    unsigned char g MEP_DEFAULT(0);
    unsigned char b MEP_DEFAULT(0);
    unsigned char a MEP_DEFAULT(255);
} GfxColor;

// Column-major 4x4, same field layout/naming as raylib's Matrix so the
// gizmo/camera math in main.cpp/model3d_doc.cpp ports unchanged.
typedef struct GfxMatrix {
    float m0, m4, m8, m12;
    float m1, m5, m9, m13;
    float m2, m6, m10, m14;
    float m3, m7, m11, m15;
} GfxMatrix;

// -- Textures / images / render targets -------------------------------

typedef struct GfxTexture2D {
    unsigned int id MEP_DEFAULT(0);
    int width MEP_DEFAULT(0);
    int height MEP_DEFAULT(0);
    int mipmaps MEP_DEFAULT(1);
    int format MEP_DEFAULT(0);
} GfxTexture2D;

typedef struct GfxImage {
    void *data MEP_DEFAULT(NULL);
    int width MEP_DEFAULT(0);
    int height MEP_DEFAULT(0);
    int mipmaps MEP_DEFAULT(1);
    int format MEP_DEFAULT(0);
} GfxImage;

typedef struct GfxRenderTexture2D {
    unsigned int id MEP_DEFAULT(0);
    GfxTexture2D texture;
    GfxTexture2D depth;
} GfxRenderTexture2D;

// -- Fonts / glyphs -----------------------------------------------------

typedef struct GfxGlyphInfo {
    int value MEP_DEFAULT(0);
    int offsetX MEP_DEFAULT(0);
    int offsetY MEP_DEFAULT(0);
    int advanceX MEP_DEFAULT(0);
    GfxImage image;
} GfxGlyphInfo;

typedef struct GfxFont {
    int baseSize MEP_DEFAULT(0);
    int glyphCount MEP_DEFAULT(0);
    int glyphPadding MEP_DEFAULT(0);
    GfxTexture2D texture;
    GfxRectangle *recs MEP_DEFAULT(NULL);
    GfxGlyphInfo *glyphs MEP_DEFAULT(NULL);
} GfxFont;

// -- 3D: mesh / material / model / camera / ray -------------------------

// Same field set/order as raylib's Mesh so model3d_doc.cpp's raylib-based
// import path and main.cpp's GPU mesh cache both port field-for-field.
typedef struct GfxMesh {
    int vertexCount MEP_DEFAULT(0);
    int triangleCount MEP_DEFAULT(0);
    float *vertices MEP_DEFAULT(NULL);
    float *texcoords MEP_DEFAULT(NULL);
    float *texcoords2 MEP_DEFAULT(NULL);
    float *normals MEP_DEFAULT(NULL);
    float *tangents MEP_DEFAULT(NULL);
    unsigned char *colors MEP_DEFAULT(NULL);
    // 32-bit, not 16 (plans/CAD_FEM_PLAN.md Part 0.4). The narrower type
    // capped an indexed mesh at 65,536 vertices, which every consumer in
    // this tree worked around the same way: by giving up on indexing and
    // uploading a flat triangle list instead (see the OBJ and VOX
    // importers' own notes, and BuildModel3DGpuMesh in main.cpp). That
    // costs three vertices per triangle where one would do, and it
    // discards the vertex *sharing* that a per-vertex field needs to
    // interpolate smoothly across a surface -- which is exactly how a FEM
    // result gets drawn (Part J.2). A finite-element mesh passes 65,536
    // vertices almost immediately, so the cap had to go either way.
    unsigned int *indices MEP_DEFAULT(NULL);
    float *animVertices MEP_DEFAULT(NULL);
    float *animNormals MEP_DEFAULT(NULL);
    unsigned char *boneIds MEP_DEFAULT(NULL);
    float *boneWeights MEP_DEFAULT(NULL);
    GfxMatrix *boneMatrices MEP_DEFAULT(NULL);
    int boneCount MEP_DEFAULT(0);
    unsigned int vaoId MEP_DEFAULT(0);
    unsigned int *vboId MEP_DEFAULT(NULL);
} GfxMesh;

#define GFX_MATERIAL_MAP_ALBEDO 0
// Metalness/normal/roughness: CHESS_SET_BENCHMARK_PLAN.md's Phase 1 basic-
// PBR material slots. Index values match raylib's own MATERIAL_MAP_*
// convention (not load-bearing here, just familiar) -- each map's
// MaterialMap::value carries the scalar roughness/metalness/normal-map-
// strength used when no texture is bound, or as a multiplier when one is.
#define GFX_MATERIAL_MAP_METALNESS 1
#define GFX_MATERIAL_MAP_NORMAL 2
#define GFX_MATERIAL_MAP_ROUGHNESS 3
#define GFX_MAX_MATERIAL_MAPS 12

// Image::format is an opaque backend-defined pixel-format id (raylib's
// PixelFormat enum in the Stage A backend) -- this is the one value
// src/ ever constructs directly (SaveImageEditorPng's raw RGBA8 export),
// so it's named here rather than left as a raylib magic number. Must
// match whatever the active backend's ExportImage expects for "8-bit
// RGBA, no compression".
#define GFX_PIXEL_FORMAT_R8G8B8A8 7
// One byte per pixel: alpha (coverage) over white -- a font atlas. Uploaded
// as a single-channel texture that samples as (1, 1, 1, coverage), a
// quarter of RGBA's GPU memory (plans/PERFORMANCE_PLAN.md 3.5). Only
// GenImageFontAtlas produces it, and only LoadTextureFromImage reads it.
#define GFX_PIXEL_FORMAT_ALPHA_WHITE 1001

typedef struct GfxMaterialMap {
    GfxTexture2D texture;
    GfxColor color;
    float value MEP_DEFAULT(0.0f);
} GfxMaterialMap;

// Deliberately opaque beyond `maps`: main.cpp reads/writes
// material.maps[kMaterialMapAlbedo/Normal/Roughness/Metalness]
// (CHESS_SET_BENCHMARK_PLAN.md's Phase 1 basic-PBR shading), but never
// touches `shader`/`params` themselves -- those stay backend-internal.
typedef struct GfxMaterial {
    GfxMaterialMap *maps MEP_DEFAULT(NULL);
    void *backend_shader MEP_DEFAULT(NULL);
    float params[4] MEP_DEFAULT({0, 0, 0, 0});
} GfxMaterial;

typedef struct GfxModel {
    GfxMatrix transform MEP_DEFAULT({});
    int meshCount MEP_DEFAULT(0);
    int materialCount MEP_DEFAULT(0);
    GfxMesh *meshes MEP_DEFAULT(NULL);
    GfxMaterial *materials MEP_DEFAULT(NULL);
    int *meshMaterial MEP_DEFAULT(NULL);
} GfxModel;

typedef struct GfxCamera3D {
    GfxVector3 position;
    GfxVector3 target;
    GfxVector3 up;
    float fovy MEP_DEFAULT(45.0f);
    MEP_ENUM_FIELD(CameraProjection, GfxCameraProjection) projection MEP_DEFAULT(gfx::CameraProjection::Perspective);
} GfxCamera3D;

// One light for the mesh shader's multi-light loop (MULTILIGHT_ANIMATION_
// PLAN.md Part A) -- deliberately its own small POD here rather than
// model3d_doc.h's Light, matching this header's usual "gfx:: doesn't know
// about the document model" layering; NativeRenderer3DBackend::
// SetSceneLights (called once per frame, mirroring SetUnlitMode's own
// per-frame-until-changed statefulness) is where a Scene's lights get
// converted into these. `direction_or_position` is a world-space
// direction (Directional, normalized before uploading) or world-space
// position (Point) depending on `type` -- same dual-purpose-by-type shape
// model3d_doc.h's own Light uses. `color` is 0..1 float (not the 0..255
// gfx::Color), since intensity multiplies it and can push components
// above 1.0 for a genuinely bright light.
typedef struct GfxSceneLight {
    MEP_ENUM_FIELD(LightType, GfxLightType) type MEP_DEFAULT(gfx::LightType::Directional);
    GfxVector3 direction_or_position;
    GfxVector3 color MEP_DEFAULT({1.0f, 1.0f, 1.0f});
    float intensity MEP_DEFAULT(1.0f);
    float range MEP_DEFAULT(10.0f);  // Point lights only
} GfxSceneLight;

typedef struct GfxRay {
    GfxVector3 position;
    GfxVector3 direction;
} GfxRay;

typedef struct GfxRayCollision {
    bool hit MEP_DEFAULT(false);
    float distance MEP_DEFAULT(0.0f);
    GfxVector3 point;
    GfxVector3 normal;
} GfxRayCollision;

typedef struct GfxBoundingBox {
    GfxVector3 min;
    GfxVector3 max;
} GfxBoundingBox;

// -- Audio ----------------------------------------------------------------

typedef struct GfxSound {
    void *backend_handle MEP_DEFAULT(NULL);
    // Mirrors raylib's Sound::frameCount: 0 after a failed LoadSound, so
    // callers can check load success without a separate IsReady query.
    unsigned int frameCount MEP_DEFAULT(0);
} GfxSound;

// A push-fed PCM16 playback stream (the YouTube player's audio track:
// samples arrive from a decoder pipe over time, so they can't be handed
// over as one finished buffer the way Sound takes them). See
// IAudioBackend::OpenAudioStream.
typedef struct GfxAudioStream {
    void *backend_handle MEP_DEFAULT(NULL);
} GfxAudioStream;

// -- Input: keys/buttons/cursor -----------------------------------------
//
// Deliberately its own enum, not raylib's KeyboardKey values reused --
// every backend (raylib today, GLFW-direct in Stage B) translates its own
// native key codes into these, so gfx::Key never depends on either
// backend's numbering. Covers exactly the KEY_* constants referenced
// anywhere in src/ today (see A2's retargeting of editor.cpp/main.cpp).
//
// A-Z and Zero-Nine are each a full, contiguous run (not just the
// letters/digits referenced by name elsewhere in src/): a few call sites
// iterate the whole alphabet or digit range with operator++ (Alt-letter
// leader-key dispatch, Alt-1..9 workspace switching), the same way
// raylib's own KEY_A..KEY_Z/KEY_ZERO..KEY_NINE are contiguous ASCII
// ranges today.
typedef enum GfxKey {
    GFX_KEY_NONE = 0,
    GFX_KEY_A,
    GFX_KEY_B,
    GFX_KEY_C,
    GFX_KEY_D,
    GFX_KEY_E,
    GFX_KEY_F,
    GFX_KEY_G,
    GFX_KEY_H,
    GFX_KEY_I,
    GFX_KEY_J,
    GFX_KEY_K,
    GFX_KEY_L,
    GFX_KEY_M,
    GFX_KEY_N,
    GFX_KEY_O,
    GFX_KEY_P,
    GFX_KEY_Q,
    GFX_KEY_R,
    GFX_KEY_S,
    GFX_KEY_T,
    GFX_KEY_U,
    GFX_KEY_V,
    GFX_KEY_W,
    GFX_KEY_X,
    GFX_KEY_Y,
    GFX_KEY_Z,
    GFX_KEY_ZERO,
    GFX_KEY_ONE,
    GFX_KEY_TWO,
    GFX_KEY_THREE,
    GFX_KEY_FOUR,
    GFX_KEY_FIVE,
    GFX_KEY_SIX,
    GFX_KEY_SEVEN,
    GFX_KEY_EIGHT,
    GFX_KEY_NINE,
    GFX_KEY_BACKSLASH,
    GFX_KEY_BACKSPACE,
    GFX_KEY_DELETE,
    GFX_KEY_DOWN,
    GFX_KEY_END,
    GFX_KEY_ENTER,
    GFX_KEY_EQUAL,
    GFX_KEY_ESCAPE,
    GFX_KEY_HOME,
    GFX_KEY_INSERT,
    GFX_KEY_KP_ENTER,
    GFX_KEY_LEFT,
    GFX_KEY_LEFT_ALT,
    GFX_KEY_LEFT_BRACKET,
    GFX_KEY_LEFT_CONTROL,
    GFX_KEY_LEFT_SHIFT,
    GFX_KEY_LEFT_SUPER,
    GFX_KEY_MINUS,
    GFX_KEY_PAGE_DOWN,
    GFX_KEY_PAGE_UP,
    GFX_KEY_RIGHT,
    GFX_KEY_RIGHT_ALT,
    GFX_KEY_RIGHT_BRACKET,
    GFX_KEY_RIGHT_CONTROL,
    GFX_KEY_RIGHT_SHIFT,
    GFX_KEY_RIGHT_SUPER,
    GFX_KEY_SPACE,
    GFX_KEY_TAB,
    GFX_KEY_UP,
} GfxKey;
typedef enum GfxMouseButton { GFX_MOUSE_BUTTON_LEFT, GFX_MOUSE_BUTTON_RIGHT, GFX_MOUSE_BUTTON_MIDDLE } GfxMouseButton;
typedef enum GfxMouseCursor { GFX_MOUSE_CURSOR_DEFAULT, GFX_MOUSE_CURSOR_POINTING_HAND, GFX_MOUSE_CURSOR_RESIZE_EW, GFX_MOUSE_CURSOR_RESIZE_NS } GfxMouseCursor;

// Only window-resizable is ever requested (see main.cpp's SetConfigFlags
// call) -- kept as a named bool rather than a raylib-style flags bitmask
// since nothing else in this app sets a second flag alongside it.

// Colors used as named constants anywhere in src/ (WHITE/BLACK/etc. --
// raylib's own CLITERAL(Color){...} values, reproduced exactly).
#define GFX_WHITE_INIT {255, 255, 255, 255}
#define GFX_BLACK_INIT {0, 0, 0, 255}
#define GFX_BLANK_INIT {0, 0, 0, 0}
#define GFX_YELLOW_INIT {253, 249, 0, 255}
#define GFX_RED_INIT {230, 41, 55, 255}
#define GFX_GREEN_INIT {0, 228, 48, 255}
#define GFX_BLUE_INIT {0, 121, 241, 255}

// Backend diagnostic log levels -- passed through to the callback
// installed via Platform::SetTraceLogCallback (raylib's own TraceLogLevel
// ordinals in the Stage A backend). Named here so main.cpp's log-file
// callback doesn't need to know which backend supplied them.
#define GFX_LOG_TRACE 1
#define GFX_LOG_DEBUG 2
#define GFX_LOG_INFO 3
#define GFX_LOG_WARNING 4
#define GFX_LOG_ERROR 5
#define GFX_LOG_FATAL 6

// Arrays of mesh/material records the way their owners release them
// (UnloadModel/UnloadMesh call free()) and initialised the way C++'s
// `new T[n]()` did: each element gets the type's defaults (a material
// map's colour is opaque, its texture has 1 mipmap). Never NULL.
GfxMesh *gfx_meshes_new(int count);
GfxMaterial *gfx_materials_new(int count);
GfxMaterialMap *gfx_material_maps_new(int count);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
namespace gfx {
using Vector2 = GfxVector2;
using Vector3 = GfxVector3;
using Rectangle = GfxRectangle;
using Color = GfxColor;
using Matrix = GfxMatrix;
using Texture2D = GfxTexture2D;
using Image = GfxImage;
using RenderTexture2D = GfxRenderTexture2D;
using GlyphInfo = GfxGlyphInfo;
using Font = GfxFont;
using Mesh = GfxMesh;
using MaterialMap = GfxMaterialMap;
using Material = GfxMaterial;
using Model = GfxModel;
using Camera3D = GfxCamera3D;
using SceneLight = GfxSceneLight;
using Ray = GfxRay;
using RayCollision = GfxRayCollision;
using BoundingBox = GfxBoundingBox;
using Sound = GfxSound;
using AudioStream = GfxAudioStream;

enum class TextureFilter : int { Point, Bilinear };

constexpr int kMaterialMapAlbedo = 0;
constexpr int kMaterialMapMetalness = 1;
constexpr int kMaterialMapNormal = 2;
constexpr int kMaterialMapRoughness = 3;
constexpr int kMaxMaterialMaps = 12;
constexpr int kPixelFormatR8G8B8A8 = 7;
constexpr int kPixelFormatAlphaWhite = 1001;

enum class Key {
    None = 0,
    A, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    Zero, One, Two, Three, Four, Five, Six, Seven, Eight, Nine,
    Backslash, Backspace, Delete, Down, End, Enter, Equal, Escape,
    Home, Insert, KpEnter, Left, LeftAlt, LeftBracket, LeftControl,
    LeftShift, LeftSuper, Minus, PageDown, PageUp, Right, RightAlt,
    RightBracket, RightControl, RightShift, RightSuper, Space, Tab, Up,
};
inline Key operator++(Key &k, int) {
    Key old = k;
    k = static_cast<Key>(static_cast<int>(k) + 1);
    return old;
}
inline bool operator<(Key a, Key b) { return static_cast<int>(a) < static_cast<int>(b); }
inline bool operator<=(Key a, Key b) { return static_cast<int>(a) <= static_cast<int>(b); }
inline bool operator>(Key a, Key b) { return static_cast<int>(a) > static_cast<int>(b); }
inline bool operator>=(Key a, Key b) { return static_cast<int>(a) >= static_cast<int>(b); }
inline int operator-(Key a, Key b) { return static_cast<int>(a) - static_cast<int>(b); }

enum class MouseButton { Left, Right, Middle };
enum class MouseCursor { Default, PointingHand, ResizeEw, ResizeNs };
inline constexpr Color White{255, 255, 255, 255};
inline constexpr Color Black{0, 0, 0, 255};
inline constexpr Color Blank{0, 0, 0, 0};
inline constexpr Color Yellow{253, 249, 0, 255};
inline constexpr Color Red{230, 41, 55, 255};
inline constexpr Color Green{0, 228, 48, 255};
inline constexpr Color Blue{0, 121, 241, 255};
constexpr int kLogTrace = 1;
constexpr int kLogDebug = 2;
constexpr int kLogInfo = 3;
constexpr int kLogWarning = 4;
constexpr int kLogError = 5;
constexpr int kLogFatal = 6;

static_assert(static_cast<int>(Key::RightSuper) == GFX_KEY_RIGHT_SUPER && static_cast<int>(Key::Up) == GFX_KEY_UP);
static_assert(static_cast<int>(CameraProjection::Orthographic) == GFX_CAMERA_PROJECTION_ORTHOGRAPHIC);
static_assert(static_cast<int>(LightType::Point) == GFX_LIGHT_TYPE_POINT);
static_assert(static_cast<int>(MouseCursor::ResizeNs) == GFX_MOUSE_CURSOR_RESIZE_NS);
static_assert(sizeof(CameraProjection) == sizeof(GfxCameraProjection) && sizeof(LightType) == sizeof(GfxLightType));
}  // namespace gfx
#endif
#undef MEP_ENUM_FIELD

#endif  // MEP_GFX_TYPES_H
