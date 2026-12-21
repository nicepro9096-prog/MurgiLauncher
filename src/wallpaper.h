#pragma once

// ── CreatorSS live .mp4 wallpaper engine ──────────────────────────────────
// Zero-bloat background renderer:
//   * Windows: IMFSourceReader (Media Foundation) decodes any .mp4 into a
//     BGRA frame buffer on a dedicated thread; the render thread uploads it
//     to one GL texture and draws a fullscreen quad with a dark frosted
//     tint + adjustable blur/dim in a single shader pass.
//   * No .mp4 (or non-Windows): a built-in procedural animated Minecraft
//     shader-meadow keeps the background alive with zero files.
//   * Decoding pauses automatically when the window is unfocused,
//     minimized or Minecraft is launching — zero in-game overhead.
//
// All calls are main-thread except the internal decode thread.

#include <filesystem>
#include <string>
#include <vector>

namespace wallpaper {

// Build GL resources + scan <exe dir>/backgrounds. Call with the GL context
// current. Safe to call once; returns false only if the shader/quad could
// not be created (procedural background still works through render()).
bool init();
void shutdown();

void set_enabled(bool on);            // "Live Wallpaper: ON/OFF"
bool enabled();

// "" = procedural meadow; otherwise an .mp4 file name inside backgrounds/.
void set_source(const std::string& name);
std::string source();
std::vector<std::string> list();      // *.mp4 names in backgrounds/, sorted
std::filesystem::path backgrounds_dir();

// Copy an arbitrary .mp4 into backgrounds/ (Windows file dialog picks it).
// Returns the new file name, or "" on failure/cancel.
std::filesystem::path pick_mp4_dialog();
std::string import_mp4(const std::filesystem::path& from);

// Decode pacing: true → the video thread produces frames this instant.
void set_playing(bool play);
bool decoding();                      // video thread actively decoding

// True while the background needs live redraws (video decoding, or the
// procedural meadow in focus) — feeds the launcher's idle-CPU gate.
bool animating();

// Accessibility: freeze the procedural animation (Reduce Motion).
void set_reduce_motion(bool on);

void set_dim(float d);                // 0.0 .. 0.9 dark tint / blur amount
float dim();

// Draw the fullscreen background (call right after glClear, before ImGui).
void render(int fb_w, int fb_h, double time_seconds);

} // namespace wallpaper
