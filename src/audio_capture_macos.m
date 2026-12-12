// macOS backend of AudioCapture (audio_capture.h): an AudioQueue input on
// the default input device, mono float32 at 48 kHz (the queue converts
// from the device's own format), with buffers delivered on the queue's
// internal thread (no run loop needed).
//
// Microphone access is a TCC permission. It is checked up front with
// AVCaptureDevice so a refusal is a clear error instead of a recording
// of silence (which is what an AudioQueue on a denied microphone
// delivers). The permission belongs to the *responsible* app: mep.app
// (whose Info.plist carries NSMicrophoneUsageDescription, see the
// justfile's install-app) or, for a mep started from a shell, the
// terminal.

#include "audio_capture.h"

#import <AVFoundation/AVFoundation.h>
#include <AudioToolbox/AudioToolbox.h>

#include <dlfcn.h>
#include <libproc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "base/mem.h"
#include "base/thread.h"

struct AudioCapture {
    AudioFramesFn fn;
    void *ctx;
    AudioQueueRef queue;
    AtomicInt running;
    Mutex mu;
    Str failure;
    int rate, channels;
};

enum { kBufferFrames = 2048, kBufferCount = 4 };  // ~43 ms at 48 kHz

static void InputCallback(void *user, AudioQueueRef queue, AudioQueueBufferRef buffer, const AudioTimeStamp *start,
                          UInt32 packets, const AudioStreamPacketDescription *desc) {
    (void)start;
    (void)packets;
    (void)desc;
    AudioCapture *impl = (AudioCapture *)user;
    if (!atomic_int_load(&impl->running)) return;
    const size_t frames = buffer->mAudioDataByteSize / (sizeof(float) * (size_t)impl->channels);
    if (frames > 0 && impl->fn) impl->fn(impl->ctx, (const float *)buffer->mAudioData, frames);
    if (atomic_int_load(&impl->running)) AudioQueueEnqueueBuffer(queue, buffer, 0, NULL);
}

// The queue stopping on its own while we still want it running means the
// device went away (unplugged, switched off).
static void RunningChanged(void *user, AudioQueueRef queue, AudioQueuePropertyID prop) {
    (void)prop;
    AudioCapture *impl = (AudioCapture *)user;
    UInt32 is_running = 0, size = sizeof is_running;
    if (AudioQueueGetProperty(queue, kAudioQueueProperty_IsRunning, &is_running, &size) != noErr) return;
    if (!is_running && atomic_int_load(&impl->running)) {
        mutex_lock(&impl->mu);
        if (impl->failure.len == 0) str_set(&impl->failure, SV_LIT("the audio input stopped (device disconnected?)"));
        mutex_unlock(&impl->mu);
    }
}

static void StatusText(Str *error, const char *what, OSStatus status) {
    if (!error) return;
    str_clear(error);
    str_appendf(error, "%s failed (OSStatus %d)", what, (int)status);
}

// TCC *kills* a process whose responsible app has no
// NSMicrophoneUsageDescription the moment it would prompt (an "app has
// crashed because it attempted to access privacy-sensitive data" report),
// so before anything triggers the prompt, find the responsible app and
// check its Info.plist. Returns false with a message when the key is
// missing; true when present or when this cannot be determined (the
// lookup goes through libsystem's responsibility_get_pid_responsible_for_pid,
// looked up at runtime since it is not in the public headers).
static bool ResponsibleAppCanPrompt(Str *error) {
    typedef pid_t (*ResponsibleFn)(pid_t);
    void *sym = dlsym(RTLD_DEFAULT, "responsibility_get_pid_responsible_for_pid");
    if (!sym) return true;
    const pid_t responsible = ((ResponsibleFn)sym)(getpid());
    if (responsible <= 0) return true;
    char path_buf[PROC_PIDPATHINFO_MAXSIZE];
    if (proc_pidpath(responsible, path_buf, sizeof path_buf) <= 0) return true;
    // Inside a bundle: <bundle>.app/Contents/MacOS/<exe> -- read the bundle's
    // Info.plist. A bare executable may carry an embedded __info_plist, which
    // CFBundleCopyInfoDictionaryForURL reads from the file itself.
    Str target = str_from_cstr(path_buf);
    const char *macos = NULL;
    for (const char *p = path_buf; (p = strstr(p, "/Contents/MacOS/")) != NULL; p++) macos = p;
    if (macos) str_truncate(&target, (size_t)(macos - path_buf));
    NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:str_cstr(&target)]];
    NSDictionary *info = CFBridgingRelease(CFBundleCopyInfoDictionaryForURL((__bridge CFURLRef)url));
    if (info[@"NSMicrophoneUsageDescription"] != nil) {
        str_free(&target);
        return true;
    }
    if (error) {
        str_clear(error);
        str_appendf(error,
                    "cannot ask for microphone access: mep's responsible app (%s) has no NSMicrophoneUsageDescription "
                    "in its Info.plist, and macOS would kill mep for asking%s",
                    str_cstr(&target),
                    strstr(str_cstr(&target), "mep.app") != NULL ? " -- reinstall it with `just install-app`"
                                                                             : "");
    }
    str_free(&target);
    return false;
}

// Returns false with a user-facing message when microphone access is
// refused. Asks (and waits for the user's answer) when it was never asked.
static bool CheckMicrophonePermission(Str *error) {
    if (@available(macOS 10.14, *)) {
        AVAuthorizationStatus status = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
        if (status == AVAuthorizationStatusNotDetermined) {
            if (!ResponsibleAppCanPrompt(error)) return false;
            dispatch_semaphore_t done = dispatch_semaphore_create(0);
            __block BOOL granted = NO;
            [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio
                                     completionHandler:^(BOOL ok) {
                                       granted = ok;
                                       dispatch_semaphore_signal(done);
                                     }];
            const long timed_out = dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(120 * NSEC_PER_SEC)));
            if (timed_out != 0) {
                if (error) str_set(error, SV_LIT("microphone permission prompt was not answered"));
                return false;
            }
            status = granted ? AVAuthorizationStatusAuthorized : AVAuthorizationStatusDenied;
        }
        if (status == AVAuthorizationStatusDenied) {
            if (error)
                str_set(error, SV_LIT("microphone access denied -- allow mep in System Settings > Privacy & Security > "
                                      "Microphone (for a mep started from a terminal, allow the terminal app), then retry"));
            return false;
        }
        if (status == AVAuthorizationStatusRestricted) {
            if (error) str_set(error, SV_LIT("microphone access is restricted by a system policy (Screen Time / MDM)"));
            return false;
        }
    }
    return true;
}

AudioCapture *audio_capture_new(void) {
    AudioCapture *c = (AudioCapture *)xcalloc(1, sizeof *c);
    mutex_init(&c->mu);
    c->rate = 48000;
    c->channels = 1;
    return c;
}

void audio_capture_free(AudioCapture *c) {
    if (!c) return;
    audio_capture_stop(c);
    mutex_destroy(&c->mu);
    str_free(&c->failure);
    free(c);
}

bool audio_capture_start(AudioCapture *c, AudioFramesFn fn, void *ctx, Str *error) {
    audio_capture_stop(c);
    mutex_lock(&c->mu);
    str_clear(&c->failure);
    mutex_unlock(&c->mu);
    if (!CheckMicrophonePermission(error)) return false;
    c->fn = fn;
    c->ctx = ctx;

    AudioStreamBasicDescription f;
    memset(&f, 0, sizeof f);
    f.mSampleRate = c->rate;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    f.mChannelsPerFrame = (UInt32)c->channels;
    f.mBitsPerChannel = 32;
    f.mBytesPerFrame = (UInt32)sizeof(float) * f.mChannelsPerFrame;
    f.mFramesPerPacket = 1;
    f.mBytesPerPacket = f.mBytesPerFrame;

    OSStatus st = AudioQueueNewInput(&f, InputCallback, c, NULL, NULL, 0, &c->queue);
    if (st != noErr) {
        c->queue = NULL;
        StatusText(error, "opening the default audio input (is there a microphone?)", st);
        return false;
    }
    AudioQueueAddPropertyListener(c->queue, kAudioQueueProperty_IsRunning, RunningChanged, c);
    for (int i = 0; i < kBufferCount; ++i) {
        AudioQueueBufferRef buf = NULL;
        st = AudioQueueAllocateBuffer(c->queue, kBufferFrames * f.mBytesPerFrame, &buf);
        if (st == noErr) st = AudioQueueEnqueueBuffer(c->queue, buf, 0, NULL);
        if (st != noErr) break;
    }
    atomic_int_store(&c->running, 1);
    if (st == noErr) st = AudioQueueStart(c->queue, NULL);
    if (st != noErr) {
        atomic_int_store(&c->running, 0);
        AudioQueueDispose(c->queue, true);
        c->queue = NULL;
        StatusText(error, "starting the audio input", st);
        return false;
    }
    return true;
}

void audio_capture_stop(AudioCapture *c) {
    atomic_int_store(&c->running, 0);
    if (c->queue) {
        // Both synchronous: once they return, no InputCallback is running
        // or will run.
        AudioQueueStop(c->queue, true);
        AudioQueueDispose(c->queue, true);
        c->queue = NULL;
    }
}

int audio_capture_sample_rate(const AudioCapture *c) { return c->rate; }
int audio_capture_channels(const AudioCapture *c) { return c->channels; }

bool audio_capture_failed(AudioCapture *c, Str *error) {
    mutex_lock(&c->mu);
    const bool failed = c->failure.len != 0;
    if (failed && error) str_set(error, str_view(&c->failure));
    mutex_unlock(&c->mu);
    return failed;
}
