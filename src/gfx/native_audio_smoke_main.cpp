// Stage B audio smoke test: exercises the actual gfx::Audio* facade
// against the native backend (device init, load, play/pause/resume,
// IsSoundPlaying, volume, unload). Takes a PCM16 WAV path as argv[1] --
// the only format the in-house ALSA backend supports (see
// MINIAUDIO_REMOVAL_PLAN.md: every real call site only ever needs WAV).
// Can't visually "see" correctness the way the 2D/3D smoke tests screenshot
// their result, so this checks the state machine mechanically: frameCount
// is nonzero after a successful load, IsSoundPlaying reflects start/pause/
// resume transitions, and nothing crashes across the whole sequence.

#include <cstdio>
#include <thread>
#include <chrono>
#include <cmath>
#include <vector>

#include "gfx/audio.h"
#include "gfx/backend_native.h"

int main(int argc, char **argv) {
    gfx::SetBackends(gfx::ToBackends(gfx::CreateNativeBackendSet()));

    if (gfx::IsAudioDeviceReady()) {
        std::fprintf(stderr, "smoke: FAILED -- device reports ready before InitAudioDevice\n");
        return 1;
    }
    gfx::InitAudioDevice();
    if (!gfx::IsAudioDeviceReady()) {
        std::fprintf(stderr, "smoke: FAILED -- IsAudioDeviceReady false after InitAudioDevice\n");
        return 1;
    }
    std::printf("smoke: audio device ready\n");

    std::vector<int16_t> tone(44100 * 2);
    for (size_t i = 0; i < tone.size(); i++)
        tone[i] = static_cast<int16_t>(2000 * std::sin(2 * 3.141592653589793 * 440 * static_cast<double>(i) / 44100));
    gfx::Sound sound = argc > 1 ? gfx::LoadSound(argv[1]) : gfx::LoadSoundFromPcm(tone.data(), tone.size(), 1, 44100);
    if (sound.frameCount == 0) {
        std::fprintf(stderr, "smoke: FAILED -- loading sound gave frameCount 0\n");
        return 1;
    }
    std::printf("smoke: loaded %u frames\n", sound.frameCount);

    gfx::SetSoundVolume(sound, 0.3f);
    gfx::PlaySound(sound);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!gfx::IsSoundPlaying(sound)) {
        std::fprintf(stderr, "smoke: FAILED -- IsSoundPlaying false shortly after PlaySound\n");
        return 1;
    }
    std::printf("smoke: playing after PlaySound, as expected\n");

    gfx::PauseSound(sound);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (gfx::IsSoundPlaying(sound)) {
        std::fprintf(stderr, "smoke: FAILED -- IsSoundPlaying true after PauseSound\n");
        return 1;
    }
    std::printf("smoke: stopped after PauseSound, as expected\n");

    gfx::ResumeSound(sound);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (!gfx::IsSoundPlaying(sound)) {
        std::fprintf(stderr, "smoke: FAILED -- IsSoundPlaying false after ResumeSound\n");
        return 1;
    }
    std::printf("smoke: playing again after ResumeSound, as expected\n");

    gfx::UnloadSound(sound);
    auto stream = gfx::OpenAudioStream(1, 44100);
    if (!stream.backend_handle) return 1;
    gfx::SetAudioStreamPaused(stream, true);
    gfx::PushAudioStream(stream, tone.data(), tone.size());
    const size_t queued = gfx::AudioStreamQueuedFrames(stream);
    const double paused_at = gfx::AudioStreamPlayedSeconds(stream);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (queued == 0 || gfx::AudioStreamQueuedFrames(stream) != queued ||
        std::abs(gfx::AudioStreamPlayedSeconds(stream) - paused_at) > 0.03) return 1;
    gfx::SetAudioStreamVolume(stream, 0.3f);
    gfx::SetAudioStreamPaused(stream, false);
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    if (gfx::AudioStreamPlayedSeconds(stream) <= paused_at) return 1;
    gfx::CloseAudioStream(stream);  // close while buffers are still in flight
    std::printf("smoke: OK -- full audio lifecycle behaved correctly\n");
    return 0;
}
