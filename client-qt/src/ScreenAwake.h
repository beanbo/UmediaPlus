#pragma once
// Keeping the screen on (2026-10-16). Android has ONE switch for it — FLAG_KEEP_SCREEN_ON on the
// activity's window — and several parts of the app want it: every open player, and the launcher (the
// app's own screensaver must come up before the TV's). Each used to flip that switch by itself, so
// one let go of what another still held: waking the app's screensaver over a paused film — or the
// saver flashing for a frame between two tracks — cleared the flag the player still held, the player
// believed it was still set and never set it again, and the TV's own screensaver opened over the
// film or the album 15 minutes after the last key press (tv_debug.log, 2026-10-16 22:42 / 22:57 / 23:30).
// Now each part only says what IT wants; the flag is the OR of everyone's holds.
//
//   hold(owner, on) — owner (any pointer that lives as long as the hold) wants the screen on, or no
//                     longer does. Releasing what was never held is a no-op.
//
// Nothing overrules the holds. The launcher's «nobody for 3 h, let the TV sleep» veto is gone
// (13.11.2026): with the flag cleared the TV did not sleep — its Yandex screensaver opened over ours
// 2 h later, at the TV's own idle timeout.
//
// Windows: the same holds drive SetThreadExecutionState (display + system). Call from the GUI thread
// — on Windows the state belongs to the calling thread, on Android the flag change is posted to the
// Android UI thread.
namespace UmpScreenAwake {
void hold(const void *owner, bool on);
}
