// C++ shim (C_MIGRATION_PLAN.md): the bridge from the C++ backend classes
// (gfx::I<X>Backend) to the C registry -- each C++ backend gets one C
// object whose ops call its virtuals. Goes when the last C++ backend does.
#include "gfx/backend.h"

#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace gfx {

namespace {

// A malloc'd copy (NULL for an empty buffer when `allow_null`).
char *MallocCopy(const void *data, size_t len, bool nul) {
    auto *p = static_cast<char *>(std::malloc(len + (nul ? 1 : 0) + (len == 0 && !nul ? 1 : 0)));
    if (len) std::memcpy(p, data, len);
    if (nul) p[len] = '\0';
    return p;
}

struct CxxPlatformAdapter {
    GfxPlatformBackend base;
    IPlatformBackend *obj;
};

IPlatformBackend *Obj(GfxPlatformBackend *self) { return reinterpret_cast<CxxPlatformAdapter *>(self)->obj; }

void Platform_InitWindow(GfxPlatformBackend *self, int width, int height, const char *title) {
    Obj(self)->InitWindow(width, height, title);
}
void Platform_CloseWindow(GfxPlatformBackend *self) {
    Obj(self)->CloseWindow();
}
bool Platform_IsWindowReady(GfxPlatformBackend *self) {
    return Obj(self)->IsWindowReady();
}
bool Platform_WindowShouldClose(GfxPlatformBackend *self) {
    return Obj(self)->WindowShouldClose();
}
void Platform_SetWindowResizable(GfxPlatformBackend *self) {
    Obj(self)->SetWindowResizable();
}
void Platform_MaximizeWindow(GfxPlatformBackend *self) {
    Obj(self)->MaximizeWindow();
}
bool Platform_IsWindowMaximized(GfxPlatformBackend *self) {
    return Obj(self)->IsWindowMaximized();
}
void Platform_SetWindowFullscreen(GfxPlatformBackend *self, bool on) {
    Obj(self)->SetWindowFullscreen(on);
}
bool Platform_SupportsWindowTitleBarToggle(GfxPlatformBackend *self) {
    return Obj(self)->SupportsWindowTitleBarToggle();
}
bool Platform_IsWindowTitleBarVisible(GfxPlatformBackend *self) {
    return Obj(self)->IsWindowTitleBarVisible();
}
void Platform_SetWindowTitleBarVisible(GfxPlatformBackend *self, bool visible) {
    Obj(self)->SetWindowTitleBarVisible(visible);
}
void Platform_SetKeyboardFocusProxy(GfxPlatformBackend *self, bool on) {
    Obj(self)->SetKeyboardFocusProxy(on);
}
void Platform_SetTargetFPS(GfxPlatformBackend *self, int fps) {
    Obj(self)->SetTargetFPS(fps);
}
bool Platform_EventsThisFrame(GfxPlatformBackend *self) {
    return Obj(self)->EventsThisFrame();
}
void Platform_WaitEvents(GfxPlatformBackend *self, double timeout_sec, int extra_fd) {
    Obj(self)->WaitEvents(timeout_sec, extra_fd);
}
int Platform_GetScreenWidth(GfxPlatformBackend *self) {
    return Obj(self)->GetScreenWidth();
}
int Platform_GetScreenHeight(GfxPlatformBackend *self) {
    return Obj(self)->GetScreenHeight();
}
double Platform_GetTime(GfxPlatformBackend *self) {
    return Obj(self)->GetTime();
}
float Platform_GetFrameTime(GfxPlatformBackend *self) {
    return Obj(self)->GetFrameTime();
}
void Platform_SetExitKey(GfxPlatformBackend *self, GfxKey key) {
    Obj(self)->SetExitKey(static_cast<Key>(key));
}
char *Platform_GetClipboardText(GfxPlatformBackend *self, size_t *out_len) {
    const std::string s = Obj(self)->GetClipboardText();
    *out_len = s.size();
    return MallocCopy(s.data(), s.size(), true);
}
void Platform_SetClipboardText(GfxPlatformBackend *self, const char *text, size_t text_len) {
    Obj(self)->SetClipboardText(std::string(text, text_len));
}
void Platform_SetMouseCursor(GfxPlatformBackend *self, GfxMouseCursor cursor) {
    Obj(self)->SetMouseCursor(static_cast<MouseCursor>(cursor));
}
void *Platform_GetNativeWindowHandle(GfxPlatformBackend *self) {
    return Obj(self)->GetNativeWindowHandle();
}
void Platform_SetTraceLogCallback(GfxPlatformBackend *self, GfxTraceLogCallback callback) {
    Obj(self)->SetTraceLogCallback(callback);
}

const GfxPlatformBackendOps kPlatformOps = {
    Platform_InitWindow,
    Platform_CloseWindow,
    Platform_IsWindowReady,
    Platform_WindowShouldClose,
    Platform_SetWindowResizable,
    Platform_MaximizeWindow,
    Platform_IsWindowMaximized,
    Platform_SetWindowFullscreen,
    Platform_SupportsWindowTitleBarToggle,
    Platform_IsWindowTitleBarVisible,
    Platform_SetWindowTitleBarVisible,
    Platform_SetKeyboardFocusProxy,
    Platform_SetTargetFPS,
    Platform_EventsThisFrame,
    Platform_WaitEvents,
    Platform_GetScreenWidth,
    Platform_GetScreenHeight,
    Platform_GetTime,
    Platform_GetFrameTime,
    Platform_SetExitKey,
    Platform_GetClipboardText,
    Platform_SetClipboardText,
    Platform_SetMouseCursor,
    Platform_GetNativeWindowHandle,
    Platform_SetTraceLogCallback,
};

struct CxxInputAdapter {
    GfxInputBackend base;
    IInputBackend *obj;
};

IInputBackend *Obj(GfxInputBackend *self) { return reinterpret_cast<CxxInputAdapter *>(self)->obj; }

bool Input_IsKeyPressed(GfxInputBackend *self, GfxKey key) {
    return Obj(self)->IsKeyPressed(static_cast<Key>(key));
}
bool Input_IsKeyPressedRepeat(GfxInputBackend *self, GfxKey key) {
    return Obj(self)->IsKeyPressedRepeat(static_cast<Key>(key));
}
bool Input_GetKeyRepeatRate(GfxInputBackend *self, double *delay_sec, double *interval_sec) {
    return Obj(self)->GetKeyRepeatRate(delay_sec, interval_sec);
}
bool Input_IsKeyDown(GfxInputBackend *self, GfxKey key) {
    return Obj(self)->IsKeyDown(static_cast<Key>(key));
}
bool Input_IsKeyReleased(GfxInputBackend *self, GfxKey key) {
    return Obj(self)->IsKeyReleased(static_cast<Key>(key));
}
GfxKey Input_GetKeyPressed(GfxInputBackend *self) {
    return static_cast<GfxKey>(Obj(self)->GetKeyPressed());
}
int Input_GetCharPressed(GfxInputBackend *self) {
    return Obj(self)->GetCharPressed();
}
bool Input_WindowFocusLostThisFrame(GfxInputBackend *self) {
    return Obj(self)->WindowFocusLostThisFrame();
}
bool Input_IsMouseButtonPressed(GfxInputBackend *self, GfxMouseButton button) {
    return Obj(self)->IsMouseButtonPressed(static_cast<MouseButton>(button));
}
bool Input_IsMouseButtonDown(GfxInputBackend *self, GfxMouseButton button) {
    return Obj(self)->IsMouseButtonDown(static_cast<MouseButton>(button));
}
bool Input_IsMouseButtonReleased(GfxInputBackend *self, GfxMouseButton button) {
    return Obj(self)->IsMouseButtonReleased(static_cast<MouseButton>(button));
}
GfxVector2 Input_GetMousePosition(GfxInputBackend *self) {
    return Obj(self)->GetMousePosition();
}
GfxVector2 Input_GetMouseWheelMoveV(GfxInputBackend *self) {
    return Obj(self)->GetMouseWheelMoveV();
}

const GfxInputBackendOps kInputOps = {
    Input_IsKeyPressed,
    Input_IsKeyPressedRepeat,
    Input_GetKeyRepeatRate,
    Input_IsKeyDown,
    Input_IsKeyReleased,
    Input_GetKeyPressed,
    Input_GetCharPressed,
    Input_WindowFocusLostThisFrame,
    Input_IsMouseButtonPressed,
    Input_IsMouseButtonDown,
    Input_IsMouseButtonReleased,
    Input_GetMousePosition,
    Input_GetMouseWheelMoveV,
};

struct CxxAudioAdapter {
    GfxAudioBackend base;
    IAudioBackend *obj;
};

IAudioBackend *Obj(GfxAudioBackend *self) { return reinterpret_cast<CxxAudioAdapter *>(self)->obj; }

void Audio_InitAudioDevice(GfxAudioBackend *self) {
    Obj(self)->InitAudioDevice();
}
bool Audio_IsAudioDeviceReady(GfxAudioBackend *self) {
    return Obj(self)->IsAudioDeviceReady();
}
GfxSound Audio_LoadSound(GfxAudioBackend *self, const char *file_name) {
    return Obj(self)->LoadSound(file_name);
}
GfxSound Audio_LoadSoundFromPcm(GfxAudioBackend *self, const int16_t *samples, size_t count, int channels, int rate) {
    return Obj(self)->LoadSoundFromPcm(samples, count, channels, rate);
}
void Audio_UnloadSound(GfxAudioBackend *self, GfxSound sound) {
    Obj(self)->UnloadSound(sound);
}
void Audio_PlaySound(GfxAudioBackend *self, GfxSound sound) {
    Obj(self)->PlaySound(sound);
}
void Audio_PauseSound(GfxAudioBackend *self, GfxSound sound) {
    Obj(self)->PauseSound(sound);
}
void Audio_ResumeSound(GfxAudioBackend *self, GfxSound sound) {
    Obj(self)->ResumeSound(sound);
}
bool Audio_IsSoundPlaying(GfxAudioBackend *self, GfxSound sound) {
    return Obj(self)->IsSoundPlaying(sound);
}
void Audio_SetSoundVolume(GfxAudioBackend *self, GfxSound sound, float volume) {
    Obj(self)->SetSoundVolume(sound, volume);
}
double Audio_GetSoundTimePlayed(GfxAudioBackend *self, GfxSound sound) {
    return Obj(self)->GetSoundTimePlayed(sound);
}
GfxAudioStream Audio_OpenAudioStream(GfxAudioBackend *self, int channels, int rate) {
    return Obj(self)->OpenAudioStream(channels, rate);
}
void Audio_CloseAudioStream(GfxAudioBackend *self, GfxAudioStream stream) {
    Obj(self)->CloseAudioStream(stream);
}
void Audio_PushAudioStream(GfxAudioBackend *self, GfxAudioStream stream, const int16_t *samples, size_t count) {
    Obj(self)->PushAudioStream(stream, samples, count);
}
size_t Audio_AudioStreamQueuedFrames(GfxAudioBackend *self, GfxAudioStream stream) {
    return Obj(self)->AudioStreamQueuedFrames(stream);
}
double Audio_AudioStreamPlayedSeconds(GfxAudioBackend *self, GfxAudioStream stream) {
    return Obj(self)->AudioStreamPlayedSeconds(stream);
}
void Audio_SetAudioStreamPaused(GfxAudioBackend *self, GfxAudioStream stream, bool paused) {
    Obj(self)->SetAudioStreamPaused(stream, paused);
}
void Audio_SetAudioStreamVolume(GfxAudioBackend *self, GfxAudioStream stream, float volume) {
    Obj(self)->SetAudioStreamVolume(stream, volume);
}

const GfxAudioBackendOps kAudioOps = {
    Audio_InitAudioDevice,
    Audio_IsAudioDeviceReady,
    Audio_LoadSound,
    Audio_LoadSoundFromPcm,
    Audio_UnloadSound,
    Audio_PlaySound,
    Audio_PauseSound,
    Audio_ResumeSound,
    Audio_IsSoundPlaying,
    Audio_SetSoundVolume,
    Audio_GetSoundTimePlayed,
    Audio_OpenAudioStream,
    Audio_CloseAudioStream,
    Audio_PushAudioStream,
    Audio_AudioStreamQueuedFrames,
    Audio_AudioStreamPlayedSeconds,
    Audio_SetAudioStreamPaused,
    Audio_SetAudioStreamVolume,
};

struct CxxTextAdapter {
    GfxTextBackend base;
    ITextBackend *obj;
};

ITextBackend *Obj(GfxTextBackend *self) { return reinterpret_cast<CxxTextAdapter *>(self)->obj; }

GfxFont Text_LoadFontFromMemory(GfxTextBackend *self, const char *file_type, const unsigned char *file_data, int data_size, int font_size, int *codepoints, int codepoint_count) {
    return Obj(self)->LoadFontFromMemory(file_type, file_data, data_size, font_size, codepoints, codepoint_count);
}
void Text_UnloadFont(GfxTextBackend *self, GfxFont font) {
    Obj(self)->UnloadFont(font);
}
void Text_SetTextureFilter(GfxTextBackend *self, GfxTexture2D texture, GfxTextureFilter filter) {
    Obj(self)->SetTextureFilter(texture, static_cast<TextureFilter>(filter));
}
GfxGlyphInfo *Text_LoadFontData(GfxTextBackend *self, const unsigned char *file_data, int data_size, int font_size, int *codepoints, int codepoint_count) {
    return Obj(self)->LoadFontData(file_data, data_size, font_size, codepoints, codepoint_count);
}
GfxImage Text_GenImageFontAtlas(GfxTextBackend *self, const GfxGlyphInfo *glyphs, GfxRectangle * *glyph_recs, int glyph_count, int font_size, int padding) {
    return Obj(self)->GenImageFontAtlas(glyphs, glyph_recs, glyph_count, font_size, padding);
}
void Text_UnloadFontData(GfxTextBackend *self, GfxGlyphInfo *glyphs, int glyph_count) {
    Obj(self)->UnloadFontData(glyphs, glyph_count);
}
void Text_FreeGlyphRects(GfxTextBackend *self, GfxRectangle *recs) {
    Obj(self)->FreeGlyphRects(recs);
}
int Text_GetGlyphIndex(GfxTextBackend *self, GfxFont font, int codepoint) {
    return Obj(self)->GetGlyphIndex(font, codepoint);
}
GfxVector2 Text_MeasureTextEx(GfxTextBackend *self, GfxFont font, const char *text, float font_size, float spacing) {
    return Obj(self)->MeasureTextEx(font, text, font_size, spacing);
}
void Text_DrawTextEx(GfxTextBackend *self, GfxFont font, const char *text, GfxVector2 position, float font_size, float spacing, GfxColor tint) {
    Obj(self)->DrawTextEx(font, text, position, font_size, spacing, tint);
}
void Text_DrawTextCodepoint(GfxTextBackend *self, GfxFont font, int codepoint, GfxVector2 position, float font_size, GfxColor tint) {
    Obj(self)->DrawTextCodepoint(font, codepoint, position, font_size, tint);
}
int Text_GetCodepointNext(GfxTextBackend *self, const char *text, int *codepoint_size) {
    return Obj(self)->GetCodepointNext(text, codepoint_size);
}

const GfxTextBackendOps kTextOps = {
    Text_LoadFontFromMemory,
    Text_UnloadFont,
    Text_SetTextureFilter,
    Text_LoadFontData,
    Text_GenImageFontAtlas,
    Text_UnloadFontData,
    Text_FreeGlyphRects,
    Text_GetGlyphIndex,
    Text_MeasureTextEx,
    Text_DrawTextEx,
    Text_DrawTextCodepoint,
    Text_GetCodepointNext,
};

struct CxxRenderer2DAdapter {
    GfxRenderer2DBackend base;
    IRenderer2DBackend *obj;
};

IRenderer2DBackend *Obj(GfxRenderer2DBackend *self) { return reinterpret_cast<CxxRenderer2DAdapter *>(self)->obj; }

void Renderer2D_BeginDrawing(GfxRenderer2DBackend *self) {
    Obj(self)->BeginDrawing();
}
void Renderer2D_EndDrawing(GfxRenderer2DBackend *self) {
    Obj(self)->EndDrawing();
}
void Renderer2D_ClearBackground(GfxRenderer2DBackend *self, GfxColor color) {
    Obj(self)->ClearBackground(color);
}
void Renderer2D_BeginScissorMode(GfxRenderer2DBackend *self, int x, int y, int width, int height) {
    Obj(self)->BeginScissorMode(x, y, width, height);
}
void Renderer2D_EndScissorMode(GfxRenderer2DBackend *self) {
    Obj(self)->EndScissorMode();
}
void Renderer2D_DrawRectangle(GfxRenderer2DBackend *self, int x, int y, int width, int height, GfxColor color) {
    Obj(self)->DrawRectangle(x, y, width, height, color);
}
void Renderer2D_DrawRectangleRec(GfxRenderer2DBackend *self, GfxRectangle rec, GfxColor color) {
    Obj(self)->DrawRectangleRec(rec, color);
}
void Renderer2D_DrawRectangleGradientEx(GfxRenderer2DBackend *self, GfxRectangle rec, GfxColor top_left, GfxColor bottom_left, GfxColor top_right, GfxColor bottom_right) {
    Obj(self)->DrawRectangleGradientEx(rec, top_left, bottom_left, top_right, bottom_right);
}
void Renderer2D_DrawRectangleLines(GfxRenderer2DBackend *self, int x, int y, int width, int height, GfxColor color) {
    Obj(self)->DrawRectangleLines(x, y, width, height, color);
}
void Renderer2D_DrawRectangleLinesEx(GfxRenderer2DBackend *self, GfxRectangle rec, float line_thick, GfxColor color) {
    Obj(self)->DrawRectangleLinesEx(rec, line_thick, color);
}
void Renderer2D_DrawRectangleRounded(GfxRenderer2DBackend *self, GfxRectangle rec, float roundness, int segments, GfxColor color) {
    Obj(self)->DrawRectangleRounded(rec, roundness, segments, color);
}
void Renderer2D_DrawRectangleRoundedLines(GfxRenderer2DBackend *self, GfxRectangle rec, float roundness, int segments, GfxColor color) {
    Obj(self)->DrawRectangleRoundedLines(rec, roundness, segments, color);
}
void Renderer2D_DrawRectangleRoundedLinesEx(GfxRenderer2DBackend *self, GfxRectangle rec, float roundness, int segments, float line_thick, GfxColor color) {
    Obj(self)->DrawRectangleRoundedLinesEx(rec, roundness, segments, line_thick, color);
}
void Renderer2D_DrawEllipseLines(GfxRenderer2DBackend *self, int center_x, int center_y, float radius_h, float radius_v, GfxColor color) {
    Obj(self)->DrawEllipseLines(center_x, center_y, radius_h, radius_v, color);
}
void Renderer2D_DrawLine(GfxRenderer2DBackend *self, int start_x, int start_y, int end_x, int end_y, GfxColor color) {
    Obj(self)->DrawLine(start_x, start_y, end_x, end_y, color);
}
void Renderer2D_DrawLineEx(GfxRenderer2DBackend *self, GfxVector2 start, GfxVector2 end, float thick, GfxColor color) {
    Obj(self)->DrawLineEx(start, end, thick, color);
}
void Renderer2D_DrawCircle(GfxRenderer2DBackend *self, int center_x, int center_y, float radius, GfxColor color) {
    Obj(self)->DrawCircle(center_x, center_y, radius, color);
}
void Renderer2D_DrawCircleV(GfxRenderer2DBackend *self, GfxVector2 center, float radius, GfxColor color) {
    Obj(self)->DrawCircleV(center, radius, color);
}
void Renderer2D_DrawCircleLines(GfxRenderer2DBackend *self, int center_x, int center_y, float radius, GfxColor color) {
    Obj(self)->DrawCircleLines(center_x, center_y, radius, color);
}
void Renderer2D_DrawRing(GfxRenderer2DBackend *self, GfxVector2 center, float inner_radius, float outer_radius, float start_angle, float end_angle, int segments, GfxColor color) {
    Obj(self)->DrawRing(center, inner_radius, outer_radius, start_angle, end_angle, segments, color);
}
void Renderer2D_DrawTriangle(GfxRenderer2DBackend *self, GfxVector2 v1, GfxVector2 v2, GfxVector2 v3, GfxColor color) {
    Obj(self)->DrawTriangle(v1, v2, v3, color);
}
void Renderer2D_DrawTriangleFan(GfxRenderer2DBackend *self, const GfxVector2 *points, int point_count, GfxColor color) {
    Obj(self)->DrawTriangleFan(points, point_count, color);
}
bool Renderer2D_CheckCollisionPointRec(GfxRenderer2DBackend *self, GfxVector2 point, GfxRectangle rec) {
    return Obj(self)->CheckCollisionPointRec(point, rec);
}
GfxImage Renderer2D_LoadImage(GfxRenderer2DBackend *self, const char *file_name) {
    return Obj(self)->LoadImage(file_name);
}
GfxImage Renderer2D_GenImageColor(GfxRenderer2DBackend *self, int width, int height, GfxColor color) {
    return Obj(self)->GenImageColor(width, height, color);
}
GfxImage Renderer2D_ImageFromImage(GfxRenderer2DBackend *self, GfxImage image, GfxRectangle rec) {
    return Obj(self)->ImageFromImage(image, rec);
}
void Renderer2D_ImageFormat(GfxRenderer2DBackend *self, GfxImage *image, int new_format) {
    Obj(self)->ImageFormat(image, new_format);
}
void Renderer2D_ImageFlipVertical(GfxRenderer2DBackend *self, GfxImage *image) {
    Obj(self)->ImageFlipVertical(image);
}
void Renderer2D_ImageCrop(GfxRenderer2DBackend *self, GfxImage *image, GfxRectangle crop) {
    Obj(self)->ImageCrop(image, crop);
}
void Renderer2D_UnloadImage(GfxRenderer2DBackend *self, GfxImage image) {
    Obj(self)->UnloadImage(image);
}
bool Renderer2D_ExportImage(GfxRenderer2DBackend *self, GfxImage image, const char *file_name) {
    return Obj(self)->ExportImage(image, file_name);
}
unsigned char *Renderer2D_ExportImageToMemory(GfxRenderer2DBackend *self, GfxImage image, const char *file_type, size_t *out_len) {
    const std::vector<unsigned char> v = Obj(self)->ExportImageToMemory(image, file_type);
    *out_len = v.size();
    return v.empty() ? nullptr : reinterpret_cast<unsigned char *>(MallocCopy(v.data(), v.size(), false));
}
GfxVector3 Renderer2D_ColorToHSV(GfxRenderer2DBackend *self, GfxColor color) {
    return Obj(self)->ColorToHSV(color);
}
GfxColor Renderer2D_ColorFromHSV(GfxRenderer2DBackend *self, float hue, float saturation, float value) {
    return Obj(self)->ColorFromHSV(hue, saturation, value);
}
GfxTexture2D Renderer2D_LoadTextureFromImage(GfxRenderer2DBackend *self, GfxImage image) {
    return Obj(self)->LoadTextureFromImage(image);
}
void Renderer2D_UpdateTexture(GfxRenderer2DBackend *self, GfxTexture2D texture, const void *pixels) {
    Obj(self)->UpdateTexture(texture, pixels);
}
void Renderer2D_UnloadTexture(GfxRenderer2DBackend *self, GfxTexture2D texture) {
    Obj(self)->UnloadTexture(texture);
}
void Renderer2D_DrawTextureEx(GfxRenderer2DBackend *self, GfxTexture2D texture, GfxVector2 position, float rotation, float scale, GfxColor tint) {
    Obj(self)->DrawTextureEx(texture, position, rotation, scale, tint);
}
void Renderer2D_DrawTextureRec(GfxRenderer2DBackend *self, GfxTexture2D texture, GfxRectangle source, GfxVector2 position, GfxColor tint) {
    Obj(self)->DrawTextureRec(texture, source, position, tint);
}
void Renderer2D_DrawTexturePro(GfxRenderer2DBackend *self, GfxTexture2D texture, GfxRectangle source, GfxRectangle dest, GfxVector2 origin, float rotation, GfxColor tint) {
    Obj(self)->DrawTexturePro(texture, source, dest, origin, rotation, tint);
}
GfxRenderTexture2D Renderer2D_LoadRenderTexture(GfxRenderer2DBackend *self, int width, int height) {
    return Obj(self)->LoadRenderTexture(width, height);
}
void Renderer2D_UnloadRenderTexture(GfxRenderer2DBackend *self, GfxRenderTexture2D target) {
    Obj(self)->UnloadRenderTexture(target);
}
void Renderer2D_BeginTextureMode(GfxRenderer2DBackend *self, GfxRenderTexture2D target) {
    Obj(self)->BeginTextureMode(target);
}
void Renderer2D_EndTextureMode(GfxRenderer2DBackend *self) {
    Obj(self)->EndTextureMode();
}
GfxImage Renderer2D_LoadImageFromTexture(GfxRenderer2DBackend *self, GfxTexture2D texture) {
    return Obj(self)->LoadImageFromTexture(texture);
}
GfxImage Renderer2D_LoadImageFromScreen(GfxRenderer2DBackend *self) {
    return Obj(self)->LoadImageFromScreen();
}
unsigned char *Renderer2D_ReadScreenPixels(GfxRenderer2DBackend *self, int width, int height) {
    return Obj(self)->ReadScreenPixels(width, height);
}

const GfxRenderer2DBackendOps kRenderer2DOps = {
    Renderer2D_BeginDrawing,
    Renderer2D_EndDrawing,
    Renderer2D_ClearBackground,
    Renderer2D_BeginScissorMode,
    Renderer2D_EndScissorMode,
    Renderer2D_DrawRectangle,
    Renderer2D_DrawRectangleRec,
    Renderer2D_DrawRectangleGradientEx,
    Renderer2D_DrawRectangleLines,
    Renderer2D_DrawRectangleLinesEx,
    Renderer2D_DrawRectangleRounded,
    Renderer2D_DrawRectangleRoundedLines,
    Renderer2D_DrawRectangleRoundedLinesEx,
    Renderer2D_DrawEllipseLines,
    Renderer2D_DrawLine,
    Renderer2D_DrawLineEx,
    Renderer2D_DrawCircle,
    Renderer2D_DrawCircleV,
    Renderer2D_DrawCircleLines,
    Renderer2D_DrawRing,
    Renderer2D_DrawTriangle,
    Renderer2D_DrawTriangleFan,
    Renderer2D_CheckCollisionPointRec,
    Renderer2D_LoadImage,
    Renderer2D_GenImageColor,
    Renderer2D_ImageFromImage,
    Renderer2D_ImageFormat,
    Renderer2D_ImageFlipVertical,
    Renderer2D_ImageCrop,
    Renderer2D_UnloadImage,
    Renderer2D_ExportImage,
    Renderer2D_ExportImageToMemory,
    Renderer2D_ColorToHSV,
    Renderer2D_ColorFromHSV,
    Renderer2D_LoadTextureFromImage,
    Renderer2D_UpdateTexture,
    Renderer2D_UnloadTexture,
    Renderer2D_DrawTextureEx,
    Renderer2D_DrawTextureRec,
    Renderer2D_DrawTexturePro,
    Renderer2D_LoadRenderTexture,
    Renderer2D_UnloadRenderTexture,
    Renderer2D_BeginTextureMode,
    Renderer2D_EndTextureMode,
    Renderer2D_LoadImageFromTexture,
    Renderer2D_LoadImageFromScreen,
    Renderer2D_ReadScreenPixels,
};

struct CxxRenderer3DAdapter {
    GfxRenderer3DBackend base;
    IRenderer3DBackend *obj;
};

IRenderer3DBackend *Obj(GfxRenderer3DBackend *self) { return reinterpret_cast<CxxRenderer3DAdapter *>(self)->obj; }

void Renderer3D_BeginMode3D(GfxRenderer3DBackend *self, GfxCamera3D camera, int render_width, int render_height) {
    Obj(self)->BeginMode3D(camera, render_width, render_height);
}
void Renderer3D_EndMode3D(GfxRenderer3DBackend *self) {
    Obj(self)->EndMode3D();
}
void Renderer3D_DrawGrid(GfxRenderer3DBackend *self, int slices, float spacing) {
    Obj(self)->DrawGrid(slices, spacing);
}
void Renderer3D_DrawLine3D(GfxRenderer3DBackend *self, GfxVector3 start, GfxVector3 end, GfxColor color) {
    Obj(self)->DrawLine3D(start, end, color);
}
void Renderer3D_DrawCube(GfxRenderer3DBackend *self, GfxVector3 position, float width, float height, float length, GfxColor color) {
    Obj(self)->DrawCube(position, width, height, length, color);
}
void Renderer3D_DrawSphere(GfxRenderer3DBackend *self, GfxVector3 center, float radius, GfxColor color) {
    Obj(self)->DrawSphere(center, radius, color);
}
void Renderer3D_DrawCylinderEx(GfxRenderer3DBackend *self, GfxVector3 start, GfxVector3 end, float start_radius, float end_radius, int sides, GfxColor color) {
    Obj(self)->DrawCylinderEx(start, end, start_radius, end_radius, sides, color);
}
void Renderer3D_DrawBoundingBox(GfxRenderer3DBackend *self, GfxBoundingBox box, GfxColor color) {
    Obj(self)->DrawBoundingBox(box, color);
}
GfxRay Renderer3D_GetScreenToWorldRayEx(GfxRenderer3DBackend *self, GfxVector2 position, GfxCamera3D camera, int width, int height) {
    return Obj(self)->GetScreenToWorldRayEx(position, camera, width, height);
}
GfxVector2 Renderer3D_GetWorldToScreenEx(GfxRenderer3DBackend *self, GfxVector3 position, GfxCamera3D camera, int width, int height) {
    return Obj(self)->GetWorldToScreenEx(position, camera, width, height);
}
GfxModel Renderer3D_LoadModel(GfxRenderer3DBackend *self, const char *file_name) {
    return Obj(self)->LoadModel(file_name);
}
void Renderer3D_UnloadModel(GfxRenderer3DBackend *self, GfxModel model) {
    Obj(self)->UnloadModel(model);
}
void Renderer3D_UnloadMesh(GfxRenderer3DBackend *self, GfxMesh mesh) {
    Obj(self)->UnloadMesh(mesh);
}
void Renderer3D_UploadMesh(GfxRenderer3DBackend *self, GfxMesh *mesh, bool dynamic) {
    Obj(self)->UploadMesh(mesh, dynamic);
}
void Renderer3D_DrawMesh(GfxRenderer3DBackend *self, GfxMesh mesh, GfxMaterial material, GfxMatrix transform) {
    Obj(self)->DrawMesh(mesh, material, transform);
}
GfxMaterial Renderer3D_LoadMaterialDefault(GfxRenderer3DBackend *self) {
    return Obj(self)->LoadMaterialDefault();
}
GfxMesh Renderer3D_GenMeshCube(GfxRenderer3DBackend *self, float width, float height, float length) {
    return Obj(self)->GenMeshCube(width, height, length);
}
GfxMesh Renderer3D_GenMeshSphere(GfxRenderer3DBackend *self, float radius, int rings, int slices) {
    return Obj(self)->GenMeshSphere(radius, rings, slices);
}
GfxMesh Renderer3D_GenMeshCylinder(GfxRenderer3DBackend *self, float radius, float height, int slices) {
    return Obj(self)->GenMeshCylinder(radius, height, slices);
}
GfxMesh Renderer3D_GenMeshCone(GfxRenderer3DBackend *self, float radius, float height, int slices) {
    return Obj(self)->GenMeshCone(radius, height, slices);
}
GfxMesh Renderer3D_GenMeshPlane(GfxRenderer3DBackend *self, float width, float length, int res_x, int res_z) {
    return Obj(self)->GenMeshPlane(width, length, res_x, res_z);
}
GfxMesh Renderer3D_GenMeshTorus(GfxRenderer3DBackend *self, float radius, float size, int rad_seg, int sides) {
    return Obj(self)->GenMeshTorus(radius, size, rad_seg, sides);
}
GfxRayCollision Renderer3D_GetRayCollisionMesh(GfxRenderer3DBackend *self, GfxRay ray, GfxMesh mesh, GfxMatrix transform) {
    return Obj(self)->GetRayCollisionMesh(ray, mesh, transform);
}
GfxRayCollision Renderer3D_GetRayCollisionBox(GfxRenderer3DBackend *self, GfxRay ray, GfxBoundingBox box) {
    return Obj(self)->GetRayCollisionBox(ray, box);
}
void Renderer3D_EnableWireMode(GfxRenderer3DBackend *self) {
    Obj(self)->EnableWireMode();
}
void Renderer3D_DisableWireMode(GfxRenderer3DBackend *self) {
    Obj(self)->DisableWireMode();
}
void Renderer3D_SetUnlitMode(GfxRenderer3DBackend *self, bool unlit) {
    Obj(self)->SetUnlitMode(unlit);
}
void Renderer3D_SetSceneLights(GfxRenderer3DBackend *self, const GfxSceneLight *lights, int count) {
    Obj(self)->SetSceneLights(lights, count);
}
void Renderer3D_BeginShadowPass(GfxRenderer3DBackend *self, GfxVector3 light_dir, GfxVector3 scene_min, GfxVector3 scene_max) {
    Obj(self)->BeginShadowPass(light_dir, scene_min, scene_max);
}
void Renderer3D_DrawMeshShadow(GfxRenderer3DBackend *self, GfxMesh mesh, GfxMatrix transform) {
    Obj(self)->DrawMeshShadow(mesh, transform);
}
void Renderer3D_EndShadowPass(GfxRenderer3DBackend *self) {
    Obj(self)->EndShadowPass();
}
void Renderer3D_PushMatrix(GfxRenderer3DBackend *self) {
    Obj(self)->PushMatrix();
}
void Renderer3D_PopMatrix(GfxRenderer3DBackend *self) {
    Obj(self)->PopMatrix();
}
void Renderer3D_TranslateMatrix(GfxRenderer3DBackend *self, float x, float y, float z) {
    Obj(self)->TranslateMatrix(x, y, z);
}
void Renderer3D_MultMatrix(GfxRenderer3DBackend *self, const float *matrix_16_column_major) {
    Obj(self)->MultMatrix(matrix_16_column_major);
}

const GfxRenderer3DBackendOps kRenderer3DOps = {
    Renderer3D_BeginMode3D,
    Renderer3D_EndMode3D,
    Renderer3D_DrawGrid,
    Renderer3D_DrawLine3D,
    Renderer3D_DrawCube,
    Renderer3D_DrawSphere,
    Renderer3D_DrawCylinderEx,
    Renderer3D_DrawBoundingBox,
    Renderer3D_GetScreenToWorldRayEx,
    Renderer3D_GetWorldToScreenEx,
    Renderer3D_LoadModel,
    Renderer3D_UnloadModel,
    Renderer3D_UnloadMesh,
    Renderer3D_UploadMesh,
    Renderer3D_DrawMesh,
    Renderer3D_LoadMaterialDefault,
    Renderer3D_GenMeshCube,
    Renderer3D_GenMeshSphere,
    Renderer3D_GenMeshCylinder,
    Renderer3D_GenMeshCone,
    Renderer3D_GenMeshPlane,
    Renderer3D_GenMeshTorus,
    Renderer3D_GetRayCollisionMesh,
    Renderer3D_GetRayCollisionBox,
    Renderer3D_EnableWireMode,
    Renderer3D_DisableWireMode,
    Renderer3D_SetUnlitMode,
    Renderer3D_SetSceneLights,
    Renderer3D_BeginShadowPass,
    Renderer3D_DrawMeshShadow,
    Renderer3D_EndShadowPass,
    Renderer3D_PushMatrix,
    Renderer3D_PopMatrix,
    Renderer3D_TranslateMatrix,
    Renderer3D_MultMatrix,
};

std::mutex g_mu;
// One adapter per C++ object, for the process lifetime: ReplaceRenderers
// compares backend identity, so the same object must map to the same C
// object every time.
std::unordered_map<const void *, void *> g_adapters;

template <class Adapter, class C, class I>
C *Wrap(I *obj, const decltype(Adapter::base.ops) ops) {
    if (!obj) return nullptr;
    std::lock_guard<std::mutex> lock(g_mu);
    void *&slot = g_adapters[obj];
    if (!slot) slot = new Adapter{C{ops}, obj};
    return &static_cast<Adapter *>(slot)->base;
}

}  // namespace

GfxPlatformBackend *ToC(IPlatformBackend *backend) { return Wrap<CxxPlatformAdapter, GfxPlatformBackend>(backend, &kPlatformOps); }
GfxInputBackend *ToC(IInputBackend *backend) { return Wrap<CxxInputAdapter, GfxInputBackend>(backend, &kInputOps); }
GfxAudioBackend *ToC(IAudioBackend *backend) { return Wrap<CxxAudioAdapter, GfxAudioBackend>(backend, &kAudioOps); }
GfxTextBackend *ToC(ITextBackend *backend) { return Wrap<CxxTextAdapter, GfxTextBackend>(backend, &kTextOps); }
GfxRenderer2DBackend *ToC(IRenderer2DBackend *backend) { return Wrap<CxxRenderer2DAdapter, GfxRenderer2DBackend>(backend, &kRenderer2DOps); }
GfxRenderer3DBackend *ToC(IRenderer3DBackend *backend) { return Wrap<CxxRenderer3DAdapter, GfxRenderer3DBackend>(backend, &kRenderer3DOps); }

void ReplaceRenderers(IRenderer2DBackend *from_2d, IRenderer2DBackend *to_2d, IRenderer3DBackend *from_3d,
                      IRenderer3DBackend *to_3d) {
    gfx_replace_renderers(ToC(from_2d), ToC(to_2d), ToC(from_3d), ToC(to_3d));
}

}  // namespace gfx
