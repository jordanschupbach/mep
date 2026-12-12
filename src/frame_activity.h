#ifndef MEP_FRAME_ACTIVITY_H
#define MEP_FRAME_ACTIVITY_H

// "Something happened that the screen may need to show": a job's output
// or exit, an agent-socket or JSON-RPC message, a queued synthetic input
// step. main()'s loop reads this to decide whether a frame is needed now
// or mep can sleep until the next event (see IdleWaitSeconds there) --
// without it an idle mep redrew every frame at the display's refresh
// rate. A counter, not a flag, so readers need no reset protocol.
//
// A pipe the main loop's idle sleep also watches, so data arriving on a
// background thread (a job's output, an agent request) wakes it at once
// instead of on its next idle tick. WakeMainLoop is safe from any thread.
// On Windows and in the browser there is no pipe: activity_wake_fd() is
// -1 and waking is a no-op (the loop polls instead).

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Records that something happened; safe from any thread. */
void activity_note(void);
/** @brief The activity counter: compare two readings to see whether anything happened between them. */
unsigned long activity_epoch(void);
/** @brief The read end of the wake pipe, for the main loop's idle wait; -1 where there is none. */
int activity_wake_fd(void);
/** @brief Wakes the main loop's idle wait at once; safe from any thread. */
void activity_wake_main_loop(void);
/** @brief Empties the wake pipe after a wake. */
void activity_drain_wakes(void);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <atomic>

namespace mep {
// What ActivityEpoch() returned was a std::atomic callers .load()ed.
struct ActivityEpochReader {
    unsigned long load(std::memory_order = std::memory_order_seq_cst) const { return activity_epoch(); }
};
inline ActivityEpochReader ActivityEpoch() { return {}; }
inline void NoteActivity() { activity_note(); }
inline int WakeFd() { return activity_wake_fd(); }
inline void WakeMainLoop() { activity_wake_main_loop(); }
inline void DrainWakes() { activity_drain_wakes(); }
}  // namespace mep
#endif

#endif  // MEP_FRAME_ACTIVITY_H
