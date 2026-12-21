#pragma once

// ── CreatorSS automatic self-updater ──────────────────────────────────────
// Async startup check against the repo's VERSION file on GitHub; when a
// newer release exists the launcher shows an "Update Available" banner.
// Clicking it downloads the fresh CreatorSS.exe to %TEMP%, writes a tiny
// self-replacing update.bat (waits for this PID, copies, relaunches,
// deletes itself) and the launcher exits — the bat finishes the swap.
//
// All calls are main-thread safe; the network work runs on detached
// threads. Non-Windows builds compile the check (curl) but updates are a
// no-op (State::Failed on click).

#include <string>

namespace updater {

enum class State {
    Idle,             // no update (or check failed — stay silent)
    Checking,         // startup VERSION query in flight
    UpdateAvailable,  // newer version found — banner visible
    Downloading,      // fetching CreatorSS.exe
    Ready,            // update staged: bat spawned, launcher may exit
    Failed,           // download/spawn error — banner offers retry
};

void start_check();                 // fire-and-forget (call once at startup)
void start_update();                // download + stage the replacement exe

State state();
double progress();                  // 0 .. 1 while Downloading
std::string latest_version();       // e.g. "1.2.0"

} // namespace updater
