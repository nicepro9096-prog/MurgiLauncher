#include "launcher.h"
#include "version_manager.h"
#include "java_launcher.h"
#include "MinecraftInstaller.h"
#include "paths.h"
#include "curl_tls.h"
#include "logger.h"
#include "wallpaper.h"
#include "updater.h"
#include "version.h"
 
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>
#include "embedded_fonts.h"
#include <GLFW/glfw3.h>
#include <GL/gl.h>

// Procedural UI sounds (Wardrobe/skins use stb_image; single-TU impl).
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>
#else
#include <sys/wait.h>
#endif
#define STB_IMAGE_IMPLEMENTATION
#include "../extern/stb/stb_image.h"

// Minimal GL 1.1 surface for the skin texture. Real Windows GL/gl.h already
// provides everything (guarded by GL_TEXTURE_2D); the Linux syntax-check
// stub header does not, so declare it here when missing.
#ifndef GL_TEXTURE_2D
#define GL_TEXTURE_2D          0x0DE1
#define GL_TEXTURE_MIN_FILTER  0x2801
#define GL_TEXTURE_MAG_FILTER  0x2800
#define GL_TEXTURE_WRAP_S      0x2802
#define GL_TEXTURE_WRAP_T      0x2803
#define GL_NEAREST             0x2600
#define GL_CLAMP_TO_EDGE       0x812F
#define GL_RGBA                0x1908
#define GL_UNSIGNED_BYTE       0x1401
#define GL_UNPACK_ALIGNMENT    0x0CF5
inline void glGenTextures(int n, unsigned int* t) {
    for (int i = 0; i < n; ++i) t[i] = 0;
}
inline void glDeleteTextures(int, const unsigned int*) {}
inline void glBindTexture(unsigned int, unsigned int) {}
inline void glTexParameteri(unsigned int, unsigned int, int) {}
inline void glPixelStorei(unsigned int, int) {}
inline void glTexImage2D(unsigned int, int, int, int, int, int, unsigned int,
                         unsigned int, const void*) {}
#endif

// GL 1.2 constant — missing from Windows' classic GL/gl.h (it stops at 1.1),
// while the Linux syntax-check stub defines nothing at all.
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
 
#include <nlohmann/json.hpp>
 
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <iterator>
#include <stdexcept>
#include <utility>
 
namespace fs = std::filesystem;
using json = nlohmann::json;
 
static const int RAM_OPTIONS[] = {512, 1024, 2048, 3072, 4096};
static const int RAM_OPTIONS_COUNT = 5;

static bool version_supports_fabric(const std::string& version) {
    if (version.size() >= 4 && version[0] == '1' && version[1] == '.') {
        size_t pos = 2;
        int minor = 0;
        while (pos < version.size() && std::isdigit((unsigned char)version[pos])) {
            minor = minor * 10 + (version[pos] - '0');
            ++pos;
        }
        return minor >= 14;
    }
    return version.rfind("26.", 0) == 0;
}

static bool version_supports_forge(const std::string& version) {
    if (version.size() >= 2 && version[0] == '1' && version[1] == '.') return true;
    if (version.rfind("26.", 0) == 0) return true;
    return false;
}
static bool version_supports_quilt(const std::string& version) {
    if (version.rfind("26.", 0) == 0) return true;
    
    int major = 0, minor = 0, patch = -1;
    if (std::sscanf(version.c_str(), "%d.%d.%d", &major, &minor, &patch) >= 2) {
        if (major != 1) return false;
        if (minor > 14) return true; 
        if (minor == 14) {
            if (patch == -1) return false;
            return patch >= 4;
        }
    }
    return false;
}

static bool version_supports_neoforge(const std::string& version) {
    if (version.rfind("1.20.", 0) == 0) return true;
    if (version == "1.21" || version.rfind("1.21.", 0) == 0) return true;
    if (version.rfind("26.", 0) == 0) return true;
    return false;
}
 
static bool nickname_char_ok(unsigned int c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_';
}
 
static std::string sanitize_nickname(const std::string& in) {
    std::string out;
    size_t i = 0;
    while (i < in.size()) {
        unsigned char b = static_cast<unsigned char>(in[i]);
        size_t len = (b < 0x80) ? 1 : (b < 0xE0) ? 2 : (b < 0xF0) ? 3 : 4;
        if (b < 0x80 && nickname_char_ok(b)) out += in[i];
        i += len;
    }
    return out;
}
 
static std::string sfmt(const std::string& tmpl, const std::string& arg) {
    auto p = tmpl.find("%s");
    if (p == std::string::npos) return tmpl;
    return tmpl.substr(0, p) + arg + tmpl.substr(p + 2);
}

// ── Адаптивная раскладка ────────────────────────────────────────────────────
// Все размеры считаются от доступной ширины строки, чтобы UI подстраивался
// под окно, язык и шрифт, а не под жёстко заданные пиксели.

// Ширина одного элемента в ряду из `count` равных элементов.
static float row_item_width(int count) {
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float avail = ImGui::GetContentRegionAvail().x;
    if (count <= 1) return avail;
    return (avail - spacing * static_cast<float>(count - 1)) / static_cast<float>(count);
}

// Ширина контрола в строке, где справа от него стоит подпись `right_label`
// (плюс `reserved` пикселей на дополнительные кнопки той же строки).
static float control_width(const char* right_label, float reserved = 0.0f) {
    const ImGuiStyle& st = ImGui::GetStyle();
    const float label_w = ImGui::CalcTextSize(right_label).x;
    const float avail = ImGui::GetContentRegionAvail().x;
    return std::max(72.0f, avail - label_w - st.ItemSpacing.x - reserved);
}

// ═══════════════════════════════════════════════════════════════════════
// [CreatorSS] Procedural UI sound effects — zero external files.
// Tiny WAV buffers are synthesized once at startup (44.1 kHz mono 16-bit)
// and played asynchronously with PlaySoundA(SND_MEMORY | SND_ASYNC).
// ═══════════════════════════════════════════════════════════════════════
namespace ui_sounds {

constexpr int kRate = 44100;
constexpr double kTwoPi = 6.28318530717958647692;
bool g_on = true;
float g_vol = 0.7f;
bool g_inited = false;
std::vector<unsigned char> g_hover, g_click, g_chime;

std::vector<unsigned char> pack_wav(const std::vector<short>& pcm) {
    const unsigned int data_bytes = static_cast<unsigned int>(pcm.size() * 2);
    std::vector<unsigned char> w(44 + data_bytes, 0);
    auto wr32 = [&](size_t off, unsigned int v) {
        w[off] = (unsigned char)(v & 0xFF); w[off + 1] = (unsigned char)((v >> 8) & 0xFF);
        w[off + 2] = (unsigned char)((v >> 16) & 0xFF); w[off + 3] = (unsigned char)((v >> 24) & 0xFF);
    };
    auto wr16 = [&](size_t off, unsigned short v) {
        w[off] = (unsigned char)(v & 0xFF); w[off + 1] = (unsigned char)((v >> 8) & 0xFF);
    };
    std::memcpy(w.data(), "RIFF", 4);
    wr32(4, 36 + data_bytes);
    std::memcpy(w.data() + 8, "WAVEfmt ", 8);
    wr32(16, 16);            // fmt chunk size
    wr16(20, 1);             // PCM
    wr16(22, 1);             // mono
    wr32(24, kRate);
    wr32(28, kRate * 2);     // byte rate
    wr16(32, 2);             // block align
    wr16(34, 16);            // bits
    std::memcpy(w.data() + 36, "data", 4);
    wr32(40, data_bytes);
    if (!pcm.empty())
        std::memcpy(w.data() + 44, pcm.data(), data_bytes);
    return w;
}

std::vector<short> synth_hover() {                 // ~12 ms soft tick
    const int n = (int)(0.012 * kRate);
    std::vector<short> pcm(n);
    for (int i = 0; i < n; ++i) {
        const double t = (double)i / kRate;
        const double env = std::exp(-t / 0.0035);
        const double v = std::sin(kTwoPi * 2200.0 * t) * env * 0.22 * g_vol;
        pcm[i] = (short)(v * 32767.0);
    }
    return pcm;
}

std::vector<short> synth_click() {                 // ~28 ms crisp UI click
    const int n = (int)(0.028 * kRate);
    std::vector<short> pcm(n);
    for (int i = 0; i < n; ++i) {
        const double t = (double)i / kRate;
        const double body = std::sin(kTwoPi * 1300.0 * t) * std::exp(-t / 0.008);
        const double tick = std::sin(kTwoPi * 3200.0 * t) * std::exp(-t / 0.0025) * 0.5;
        const double v = (body + tick) * 0.5 * g_vol;
        pcm[i] = (short)(std::max(-1.0, std::min(1.0, v)) * 32767.0);
    }
    return pcm;
}

std::vector<short> synth_chime() {                 // two-note upward chime
    const int n = (int)(0.42 * kRate);
    std::vector<short> pcm(n);
    auto note = [&](double freq, double start, double len, double amp, double tau) {
        const int i0 = (int)(start * kRate);
        const int i1 = std::min(n, (int)((start + len) * kRate));
        for (int i = i0; i < i1; ++i) {
            const double t = (double)(i - i0) / kRate;
            const double env = std::exp(-t / tau) * std::min(1.0, t / 0.004);
            const double v = (std::sin(kTwoPi * freq * t) +
                              0.30 * std::sin(kTwoPi * freq * 2.0 * t)) * env * amp * g_vol;
            pcm[i] += (short)(v * 32767.0);
        }
    };
    note(659.26, 0.00, 0.20, 0.36, 0.11);   // E5
    note(880.00, 0.13, 0.29, 0.36, 0.13);   // A5
    return pcm;
}

void rebuild() {
    g_hover = pack_wav(synth_hover());
    g_click = pack_wav(synth_click());
    g_chime = pack_wav(synth_chime());
}

void init() {
    if (g_inited) return;
    g_inited = true;
    rebuild();
}

void set_enabled(bool on) { g_on = on; }
void set_volume(float v) {
    v = std::max(0.0f, std::min(1.0f, v));
    if (std::fabs(v - g_vol) < 0.001f) return;
#ifdef _WIN32
    PlaySoundA(nullptr, nullptr, 0);   // stop before swapping buffers
#endif
    g_vol = v;
    if (g_inited) rebuild();
}
bool enabled() { return g_on; }
float volume() { return g_vol; }

void play(const std::vector<unsigned char>& buf, bool sync) {
    if (!g_on || buf.empty()) return;
#ifdef _WIN32
    PlaySoundA(reinterpret_cast<const char*>(buf.data()), nullptr,
               SND_MEMORY | SND_NODEFAULT | (sync ? SND_SYNC : SND_ASYNC));
#else
    (void)sync;   // sounds are Windows-only by design
#endif
}
void play_hover() { play(g_hover, false); }
void play_click() { play(g_click, false); }
void play_launch() { play(g_chime, true); }   // sync: must finish before exit

} // namespace ui_sounds

// ═══════════════════════════════════════════════════════════════════════
// [CreatorSS] UI polish layer: theme palette, frame-rate-independent hover
// easing (ImLerp-style), smooth list scrolling and rounded slate cards.
// Everything here is lightweight — no extra shaders, no per-frame heap
// traffic — so startup stays instant on Intel HD 520 graphics.
// ═══════════════════════════════════════════════════════════════════════
namespace ui_polish {

// Theme: deep dark charcoal bg, slate-silver cards, crimson accents.
const ImVec4 kBg        (0.0706f, 0.0745f, 0.0863f, 1.0f); // #121316
const ImVec4 kCard      (0.1176f, 0.1255f, 0.1490f, 1.0f); // #1E2026
const ImVec4 kCardHover (0.1569f, 0.1647f, 0.1961f, 1.0f); // #282A32
const ImVec4 kCardActive(0.1882f, 0.1961f, 0.2353f, 1.0f); // #30323C
const ImVec4 kBorder    (0.5412f, 0.5647f, 0.6196f, 0.40f); // #8A909E
const ImVec4 kText      (0.9529f, 0.9569f, 0.9647f, 1.0f); // #F3F4F6
const ImVec4 kMuted     (0.5412f, 0.5647f, 0.6196f, 1.0f); // #8A909E
ImVec4 kAccent    (0.8824f, 0.1137f, 0.2824f, 1.0f); // #E11D48 (live)
ImVec4 kAccentHi  (0.9843f, 0.4431f, 0.5216f, 1.0f); // #FB7185 (derived once accent moves)
ImVec4 kAccentDk  (0.6863f, 0.0902f, 0.2196f, 1.0f); // pressed crimson
static ImVec4 g_accent_target(0.8824f, 0.1137f, 0.2824f, 1.0f);
inline void set_accent(const ImVec4& c) { g_accent_target = c; }

// Accessibility / Customize globals (written once per frame from settings).
float g_card_opacity = 0.76f;   // card ChildBg alpha (frosted glass)
const ImVec4 kFrost(15.0f / 255.0f, 18.0f / 255.0f, 24.0f / 255.0f, 1.0f);
bool  g_high_contrast = false;  // borders snap to white
bool  g_reduce_motion = false;  // all easing becomes instant
const ImVec4 kError     (0.9765f, 0.4196f, 0.4196f, 1.0f); // #F96B6B

inline ImVec4 mix4(const ImVec4& a, const ImVec4& b, float k) {
    return ImVec4(a.x + (b.x - a.x) * k, a.y + (b.y - a.y) * k,
                  a.z + (b.z - a.z) * k, a.w + (b.w - a.w) * k);
}
inline ImVec4 brighten(const ImVec4& c, float k = 0.12f) {
    return ImVec4(std::min(c.x + k, 1.0f), std::min(c.y + k, 1.0f),
                  std::min(c.z + k, 1.0f), c.w);
}

// ── Frame-rate-independent hover/active easing ───────────────────────────
// A per-button eased factor stored across frames; exponential smoothing
// uses DeltaTime, so 30 FPS and 144 FPS produce identical transitions.
std::vector<std::pair<ImGuiID, float>> g_btn_anim;
bool g_ui_anim = false;   // set while any easing is still settling this frame

// Smooth accent: lerp kAccent → target, derive hi/dk shades from it.
// Reduce Motion applies the new accent instantly (no colour animation).
inline void update_theme(float dt, bool reduce) {
    const ImVec4& t = g_accent_target;
    const float d = std::fabs(kAccent.x - t.x) + std::fabs(kAccent.y - t.y) +
                    std::fabs(kAccent.z - t.z);
    if (d < 0.0015f) {
        if (d > 0.0f) {
            kAccent = t;
            kAccentHi = mix4(t, ImVec4(1, 1, 1, 1), 0.38f);
            kAccentDk = mix4(t, ImVec4(0, 0, 0, 1), 0.35f);
        }
        return;
    }
    const float k = reduce ? 1.0f : 1.0f - std::exp(-9.0f * dt);
    kAccent = mix4(kAccent, t, k);
    kAccentHi = mix4(kAccent, ImVec4(1, 1, 1, 1), 0.38f);
    kAccentDk = mix4(kAccent, ImVec4(0, 0, 0, 1), 0.35f);
    g_ui_anim = true;
}

// The ImGui style colours that snapshot the accent at setup_imgui() are
// refreshed from the live trio — ~16 writes, negligible per frame.
inline void apply_accent_style(ImGuiStyle& st) {
    ImVec4* c = st.Colors;
    c[ImGuiCol_ScrollbarGrabActive]  = ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.85f);
    c[ImGuiCol_CheckMark]            = kAccentHi;
    c[ImGuiCol_SliderGrab]           = kAccent;
    c[ImGuiCol_SliderGrabActive]     = kAccentHi;
    c[ImGuiCol_Header]               = ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.35f);
    c[ImGuiCol_HeaderHovered]        = ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.55f);
    c[ImGuiCol_HeaderActive]         = kAccent;
    c[ImGuiCol_SeparatorHovered]     = ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.60f);
    c[ImGuiCol_SeparatorActive]      = kAccent;
    c[ImGuiCol_ResizeGrip]           = ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.20f);
    c[ImGuiCol_ResizeGripHovered]    = ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.50f);
    c[ImGuiCol_ResizeGripActive]     = kAccent;
    c[ImGuiCol_PlotHistogram]        = kAccent;
    c[ImGuiCol_PlotHistogramHovered] = kAccentHi;
    c[ImGuiCol_DragDropTarget]       = kAccentHi;
    c[ImGuiCol_NavCursor]            = kAccentHi;
}

inline float ease_t(float cur, bool target, float dt) {
    if (g_reduce_motion) return target ? 1.0f : 0.0f;   // instant, no motion
    const float k = 1.0f - std::exp(-14.0f * dt);
    return cur + ((target ? 1.0f : 0.0f) - cur) * k;
}

// ── Minecraft "Ore UI" 3D beveled buttons ────────────────────────────────
// Chunky tactile buttons: 2px dark outer border, bright top highlight,
// 4px bottom shadow lip, subtle inner bevel and a smooth 2px press shift.
struct McPalette { ImVec4 face, top, lip, hover, text, border; };

inline McPalette mc_primary() {            // PLAY CREATORSS — emerald green
    return McPalette{
        ImVec4(0.2353f, 0.5216f, 0.1529f, 1.0f),  // #3C8527 face
        ImVec4(0.3216f, 0.6471f, 0.2078f, 1.0f),  // #52A535 top highlight
        ImVec4(0.1647f, 0.3922f, 0.1098f, 1.0f),  // #2A641C bottom lip
        ImVec4(0.4235f, 0.7647f, 0.2863f, 1.0f),  // #6CC349 hover
        kText, ImVec4(0.0863f, 0.1686f, 0.0549f, 1.0f)};   // #162B0E border
}
inline McPalette mc_secondary() {          // sleek dark slate
    return McPalette{
        ImVec4(0.1686f, 0.1804f, 0.2118f, 1.0f),  // #2B2E36
        ImVec4(0.2627f, 0.2824f, 0.3294f, 1.0f),  // #434854
        ImVec4(0.1020f, 0.1098f, 0.1294f, 1.0f),  // #1A1C21
        ImVec4(0.2275f, 0.2471f, 0.2902f, 1.0f),  // #3A3F4A hover
        kText, ImVec4(0.0588f, 0.0667f, 0.0784f, 1.0f)};
}
inline McPalette mc_active() {             // active tab / highlight (accent-driven)
    return McPalette{
        kAccent,
        kAccentHi,
        kAccentDk,                          // pressed lip
        kAccentHi,                          // hover
        kText,
        mix4(kAccentDk, ImVec4(0, 0, 0, 1), 0.35f)};   // darker outer border
}

std::vector<std::pair<ImGuiID, float>> g_press_anim;  // press-shift easing

std::string label_display(const char* label) {
    const char* h = std::strstr(label, "##");
    if (!h) h = std::strstr(label, "###");
    return h ? std::string(label, h) : std::string(label);
}

bool MinecraftButton(const char* label, const ImVec2& size_arg, const McPalette& pal,
                     bool hover_tick = false, float text_scale = 1.0f) {
    ImVec2 sz = size_arg;
    if (sz.x <= 0.0f) sz.x = ImGui::GetContentRegionAvail().x;
    if (sz.y <= 0.0f) sz.y = ImGui::GetFrameHeight() + 8.0f;   // chunky default
    sz.x = std::max(1.0f, sz.x);
    sz.y = std::max(1.0f, sz.y);

    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(label, sz);
    const ImGuiID id = ImGui::GetID(label);
    const bool pressed = ImGui::IsItemClicked();
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();

    // Frame-rate-independent hover ease (ImLerp-style) ...
    float t = 0.0f;
    for (const auto& pr : g_btn_anim)
        if (pr.first == id) { t = pr.second; break; }
    const float nt = ease_t(t, hot, ImGui::GetIO().DeltaTime);
    if (std::fabs(nt - (hot ? 1.0f : 0.0f)) > 0.02f) g_ui_anim = true;
    bool found = false;
    for (auto& pr : g_btn_anim)
        if (pr.first == id) { pr.second = nt; found = true; break; }
    if (!found) g_btn_anim.emplace_back(id, nt);
    if (g_btn_anim.size() > 256) {
        g_btn_anim.erase(std::remove_if(g_btn_anim.begin(), g_btn_anim.end(),
            [](const std::pair<ImGuiID, float>& pr) { return pr.second < 0.01f; }),
            g_btn_anim.end());
    }
    // Hover tick: fires once per hover entry on primary buttons / tabs.
    if (hover_tick && hot && t < 0.25f) ui_sounds::play_hover();

    // ... and a smooth 2px downward press shift.
    float pt = 0.0f;
    for (const auto& pr : g_press_anim)
        if (pr.first == id) { pt = pr.second; break; }
    const bool down = ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const float npt = ease_t(pt, down, ImGui::GetIO().DeltaTime * 2.5f);
    if (std::fabs(npt - (down ? 1.0f : 0.0f)) > 0.03f) g_ui_anim = true;
    found = false;
    for (auto& pr : g_press_anim)
        if (pr.first == id) { pr.second = npt; found = true; break; }
    if (!found) g_press_anim.emplace_back(id, npt);
    if (g_press_anim.size() > 256) {
        g_press_anim.erase(std::remove_if(g_press_anim.begin(), g_press_anim.end(),
            [](const std::pair<ImGuiID, float>& pr) { return pr.second < 0.01f; }),
            g_press_anim.end());
    }

    // ── Draw: crisp integer-pixel 3D bevel ──────────────────────────────
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float press = npt * 2.0f;
    const float x0 = std::floor(p.x);
    const float y0 = std::floor(p.y) + press;
    const float x1 = std::floor(p.x + sz.x);
    const float y1 = std::floor(p.y + sz.y) + press;

    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), ImGui::GetColorU32(pal.border));  // 2px outer border
    const ImVec2 f0(x0 + 2.0f, y0 + 2.0f), f1(x1 - 2.0f, y1 - 2.0f);
    const ImVec4 face = mix4(pal.face, pal.hover, nt);
    dl->AddRectFilled(f0, f1, ImGui::GetColorU32(face));                                 // face
    dl->AddRectFilled(f0, ImVec2(f1.x, f0.y + 3.0f),
                      ImGui::GetColorU32(mix4(pal.top, pal.hover, nt * 0.5f)));          // top highlight
    dl->AddRectFilled(ImVec2(f0.x, f1.y - 4.0f), f1,
                      ImGui::GetColorU32(pal.lip));                                      // bottom shadow lip
    dl->AddRectFilled(ImVec2(f0.x, f0.y + 3.0f), ImVec2(f1.x, f0.y + 4.0f),
                      ImGui::GetColorU32(mix4(face, ImVec4(0, 0, 0, 1), 0.30f)));        // inner bevel shade
    dl->AddRectFilled(ImVec2(f0.x, f0.y + 4.0f), ImVec2(f0.x + 1.0f, f1.y - 4.0f),
                      ImGui::GetColorU32(mix4(face, ImVec4(1, 1, 1, 1), 0.10f)));        // inner bevel light

    // Text: geometric pixel-snapped centering with a 1px Minecraft shadow.
    const std::string disp = label_display(label);
    if (!disp.empty()) {
        ImFont* font = ImGui::GetFont();
        const float fsz = ImGui::GetFontSize() * text_scale;
        const ImVec2 ts = font->CalcTextSizeA(fsz, FLT_MAX, 0.0f, disp.c_str());
        const float tx = std::floor(x0 + (x1 - x0 - ts.x) * 0.5f);
        const float ty = std::floor(y0 + (y1 - y0 - ts.y) * 0.5f);
        dl->AddText(font, fsz, ImVec2(tx + 1.0f, ty + 1.0f),
                    IM_COL32(0, 0, 0, 160), disp.c_str());
        dl->AddText(font, fsz, ImVec2(tx, ty), ImGui::GetColorU32(pal.text), disp.c_str());
    }
    return pressed;
}

// Centered content column (max 860px) so controls never stretch edge-to-edge.
void panel_indent() {
    const float avail = ImGui::GetContentRegionAvail().x;
    if (avail > 1120.0f)
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - 1120.0f) * 0.5f);
}

// Procedural Minecraft grass/deepslate banner header (no image files).
void draw_banner(const char* title) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const float h = 56.0f;
    const float cell = 8.0f;
    static const ImU32 kDeep[4]  = {0xFF2E2E30, 0xFF3A3A3D, 0xFF262628, 0xFF444447};
    static const ImU32 kGrass[4] = {0xFF5B8731, 0xFF6FA33C, 0xFF7CB342, 0xFF4E7A29};
    auto hashc = [](int x, int y) {
        unsigned int n = (unsigned int)(x * 374761393 + y * 668265263);
        n = (n ^ (n >> 13)) * 1274126177u;
        return n;
    };
    const int cols = (int)std::ceil(w / cell);
    const int grass_rows = 2;
    const int rows = (int)std::ceil(h / cell);
    for (int ry = 0; ry < rows; ++ry) {
        for (int cx = 0; cx < cols; ++cx) {
            const unsigned int n = hashc(cx, ry);
            const ImVec2 c0(p.x + cx * cell, p.y + ry * cell);
            const ImVec2 c1(std::min(c0.x + cell, p.x + w), std::min(c0.y + cell, p.y + h));
            const ImU32 col = (ry < grass_rows) ? kGrass[n & 3] : kDeep[(n >> 2) & 3];
            dl->AddRectFilled(c0, c1, col);
        }
    }
    // Dark lip under the grass strip.
    dl->AddRectFilled(ImVec2(p.x, p.y + grass_rows * cell - 2.0f),
                      ImVec2(p.x + w, p.y + grass_rows * cell),
                      IM_COL32(20, 34, 14, 220));
    // Title with the classic 1px drop shadow, pixel-snapped.
    ImFont* font = ImGui::GetFont();
    const float fsz = ImGui::GetFontSize() * 1.25f;
    const ImVec2 ts = font->CalcTextSizeA(fsz, FLT_MAX, 0.0f, title);
    const float tx = std::floor(p.x + 14.0f);
    const float ty = std::floor(p.y + (h - ts.y) * 0.5f);
    dl->AddText(font, fsz, ImVec2(tx + 2.0f, ty + 2.0f), IM_COL32(0, 0, 0, 190), title);
    dl->AddText(font, fsz, ImVec2(tx, ty), IM_COL32(243, 244, 246, 255), title);
    ImGui::Dummy(ImVec2(w, h));
}

// ── Smooth scrolling for list windows ────────────────────────────────────
// The wheel is intercepted in a GLFW scroll callback chained right after
// the ImGui backend's: events landing on a registered list window feed the
// eased target instead of ImGui's instant jump. Scrolling then eases with
// exponential, frame-rate-independent smoothing.
struct SmoothScroll {
    bool reg = false;        // a smooth-scroll window was drawn last frame
    bool popup_last = false; // a popup was open last frame (don't steal wheel)
    ImGuiID id = 0, active_id = 0;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // last-frame rect (screen space)
    float target = 0;
    bool has = false;
    bool drag = false;
};
SmoothScroll g_ss;
GLFWscrollfun g_prev_scroll = nullptr;

// Installed from setup_imgui() after ImGui_ImplGlfw_InitForOpenGL().
void install_smooth_scroll(GLFWwindow* window) {
    g_prev_scroll = glfwSetScrollCallback(window, [](GLFWwindow* w, double dx, double dy) {
        if (g_ss.reg && !g_ss.popup_last && dy != 0.0) {
            double mx = 0, my = 0;
            glfwGetCursorPos(w, &mx, &my);
            if (mx >= g_ss.x0 && mx <= g_ss.x1 && my >= g_ss.y0 && my <= g_ss.y1) {
                const ImGuiStyle& st = ImGui::GetStyle();
                const float step =
                    st.FontSizeBase * st.FontScaleMain * st.FontScaleDpi * 3.0f;
                g_ss.target -= static_cast<float>(dy) * step;
                g_ss.has = true;
                return;   // consumed — no instant jump from ImGui
            }
        }
        if (g_prev_scroll) g_prev_scroll(w, dx, dy);
    });
}

// Called inside the list window after its content was submitted.
void ss_apply(ImGuiID id) {
    g_ss.reg = true;
    const ImVec2 wp = ImGui::GetWindowPos();
    const ImVec2 ws = ImGui::GetWindowSize();
    g_ss.id = id;
    g_ss.x0 = wp.x; g_ss.y0 = wp.y; g_ss.x1 = wp.x + ws.x; g_ss.y1 = wp.y + ws.y;

    if (g_ss.active_id != id) {
        g_ss.active_id = id;
        g_ss.has = false;
        g_ss.drag = false;
    }
    const float cur = ImGui::GetScrollY();

    // While the scrollbar itself is being dragged, follow it, don't ease.
    const ImGuiStyle& st = ImGui::GetStyle();
    const ImVec2 mp = ImGui::GetIO().MousePos;
    const bool over_sb = mp.x >= wp.x + ws.x - st.ScrollbarSize - 2.0f &&
                         mp.x <= wp.x + ws.x && mp.y >= wp.y && mp.y <= wp.y + ws.y;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        g_ss.drag = false;
    } else if (g_ss.drag || (over_sb && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 4.0f))) {
        g_ss.drag = true;
    }
    if (g_ss.drag) { g_ss.target = cur; return; }

    if (!g_ss.has) { g_ss.target = cur; g_ss.has = true; }
    const float max_y = ImGui::GetScrollMaxY();
    g_ss.target = std::clamp(g_ss.target, 0.0f, max_y);
    if (std::fabs(g_ss.target - cur) > 0.5f) {
        const float k = g_reduce_motion ? 1.0f
            : 1.0f - std::exp(-16.0f * ImGui::GetIO().DeltaTime);
        ImGui::SetScrollY(cur + (g_ss.target - cur) * k);
        g_ui_anim = true;
    } else {
        g_ss.target = cur;   // settled — stop animating
    }
}

// Rounded slate card: bordered, padded, auto-height — content never clips.
// Frosted dark-glass cards: rgba(15,18,24,g_card_opacity) with a crisp
// 1px hairline border, so the animated .mp4 wallpaper shines through while
// every label stays 100% readable. ChildBg alpha follows the Card Opacity
// slider; High-Contrast Borders snaps the hairline to near-white. `size` +
// `auto_h` let callers pin a height (Play page columns / action bar).
// Pushes stay balanced across card_end().
bool card_begin(const char* id, const ImVec2& pad = ImVec2(18, 14),
                const ImVec2& size = ImVec2(0, 0), bool auto_h = true) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, pad);
    ImGui::PushStyleColor(ImGuiCol_ChildBg,
        ImVec4(kFrost.x, kFrost.y, kFrost.z, g_card_opacity));
    ImGui::PushStyleColor(ImGuiCol_Border,
        g_high_contrast ? ImVec4(1.0f, 1.0f, 1.0f, 0.90f)
                        : ImVec4(kBorder.x, kBorder.y, kBorder.z, 0.55f));
    const ImGuiChildFlags flags = ImGuiChildFlags_Borders |
        (auto_h ? ImGuiChildFlags_AutoResizeY : ImGuiChildFlags_None);
    return ImGui::BeginChild(id, size, flags);
}
void card_end(bool spacing = true) {
    ImGui::EndChild();
    ImGui::PopStyleColor();   // border
    ImGui::PopStyleColor();   // child bg
    ImGui::PopStyleVar();
    if (spacing) ImGui::Dummy(ImVec2(0, 4));
}

void page_title(const char* title) {
    ImGui::PushStyleColor(ImGuiCol_Text, kText);
    ImGui::TextUnformatted(title);
    ImGui::PopStyleColor();
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, 6));
}

// Small crimson check mark drawn without relying on a Unicode glyph.
inline void draw_check(const ImVec2& pos, float s, ImU32 col) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddLine(ImVec2(pos.x + 1.0f, pos.y + s * 0.55f),
                ImVec2(pos.x + s * 0.40f, pos.y + s * 0.90f), col, 2.0f);
    dl->AddLine(ImVec2(pos.x + s * 0.40f, pos.y + s * 0.90f),
                ImVec2(pos.x + s, pos.y + s * 0.10f), col, 2.0f);
}

} // namespace ui_polish

static const L10n& l10n_en() {
    static const L10n L{
                "CreatorSS", "Language", "Nickname", "Version", "Mod Loader:",
            "Ultra FPS Profile (one-click)",
        "One-click Fabric performance pack from Modrinth: Sodium, Lithium,\nFerriteCore, ImmediatelyFast, Entity Culling, ModernFix,\nBadOptimizations, More Culling, Noisium, Dynamic FPS\n(+ Fabric API). Every launch also rewrites options.txt for max FPS\non Intel/iGPUs: render distance 6, simulation distance 5, VSync off,\nsmooth lighting off, particles minimal, entity shadows off.",
             "Mods require the Fabric loader (select it above)",
         "Vanilla Minecraft cannot load mods.\nSwitch Mod Loader to Fabric to enable mods.",
              "My Mods", "Mods folder for this Fabric version.\nDrop your .jar files here — they load on launch.\nEach Minecraft version has its own folder — no mod conflicts.",
         "Fabric for %s is not installed yet — press Play first", "Resource Packs",
                 "Shared resource packs folder (~/.minecraft/resourcepacks).\nDownload a resource pack .zip and put it here —\nit will appear in the in-game resource pack list.",
          "Memory allocation:", "Selected: %d MB", "PLAY CREATORSS", "Ready", "Preparing...",
           "Installing Vanilla %s...", "Installing Fabric for %s...", "Fabric installed: %s",
               "Installation failed: %s", "Installing Ultra FPS mod pack...",
                  "Mods failed (see terminal), launching without them", "Launching %s...",
         "Game launched!", "Launch failed! Check the terminal.",
          "TTF font not found - Russian UI would show question marks (staying English)",
         "Invalid characters removed (A-Z, a-z, 0-9, _ only)",
         "Failed to load versions. Check your internet connection.",
         "The version list is empty. Click Reload to retry.\nIf the problem persists, see creatorss.log.\nOn Windows, make sure cacert.pem is next to the .exe.",
         "Reload", "Loading versions...", "(%.2f MB/s)", "— %d:%02d left", "checking...",
         "Settings", "Close",
         "Account:", "Offline (local)", "Microsoft",
         "Sign in with Microsoft", "Sign out",
         "Open %s and enter this code: %s",
         "Waiting for approval in the browser...",
         "Signed in as %s",
         "Microsoft sign-in failed: %s",
         "Sign in with Microsoft in Settings first",
         "Microsoft session expired — sign in again",
        // ── Pages & polish (sidebar layout) ──
        "Play", "Versions", "FPS & Mods", "Console",
        "Search versions...", "No versions match the filter.",
        "All", "Releases", "Snapshots", "Old Beta/Alpha", "Fabric",
        "release", "snapshot", "old",
        "Source:", "Launcher log", "Game output",
        "Reload", "Auto-scroll", "No output yet — launch the game or trigger an error and it will show up here.",
        "Extreme Potato / Max FPS",
        "Aggressive options.txt profile (render distance 6, simulation 5,\nVSync off, smooth lighting off, particles minimal, entity shadows off,\nmipmap levels 0) plus dual-core Java flags\n(-XX:ConcGCThreads=2 -XX:ParallelGCThreads=2) for the i5-6300U.",
        "Fetched from Modrinth — a mod without a build for the selected version is skipped safely.",
        "Manage",
    };
    return L;
}
 
static const L10n& l10n_ru() {
    static const L10n L{
                "CreatorSS", "Язык", "Никнейм", "Версия", "Загрузчик модов:",
            "Ultra FPS Profile (в один клик)",
        "Один клик — пакет оптимизации Fabric с Modrinth: Sodium, Lithium,\nFerriteCore, ImmediatelyFast, Entity Culling, ModernFix,\nBadOptimizations, More Culling, Noisium, Dynamic FPS\n(+ Fabric API). Каждый запуск переписывает options.txt под максимум FPS\nна встроенной графике: рендер 6, симуляция 5, VSync выключен,\nплавное освещение выкл., частицы минимум, тени сущностей выкл.",
             "Моды требуют загрузчик Fabric (выберите выше)",
         "Ванильный Minecraft не умеет загружать моды.\nПереключите Mod Loader на Fabric.",
              "Мои моды", "Папка модов этой Fabric-версии.\nКидайте сюда свои .jar — они загрузятся при запуске.\nУ каждой версии своя папка — моды не конфликтуют.",
         "Fabric для %s ещё не установлена — сначала нажмите Play", "Ресурспаки",
                 "Общая папка ресурспаков (~/.minecraft/resourcepacks).\nСкачайте .zip ресурспака и положите сюда —\nон появится в списке в настройках игры.",
          "Выделение памяти:", "Выбрано: %d МБ", "ИГРАТЬ CREATORSS", "Готов к запуску", "Подготовка...",
           "Установка Vanilla %s...", "Установка Fabric для %s...", "Fabric установлена: %s",
               "Ошибка установки: %s", "Установка пакета Ultra FPS...",
                  "Моды не установились (см. терминал), запускаю без них", "Запуск %s...",
         "Игра запущена!", "Ошибка запуска! Проверьте терминал.",
          "Не найден TTF-шрифт — русский интерфейс покажет вопросики (остаюсь на английском)",
         "Убраны недопустимые символы (только A-Z, a-z, 0-9, _)",
         "Не удалось загрузить список версий. Проверьте подключение к интернету.",
         "Список версий пуст. Нажмите Reload, чтобы повторить.\nЕсли проблема повторяется — смотрите creatorss.log.\nНа Windows убедитесь, что cacert.pem лежит рядом с .exe.",
         "Обновить", "Загрузка версий...", "(%.2f МБ/с)", "— осталось %d:%02d", "проверка...",
         "Настройки", "Закрыть",
         "Аккаунт:", "Офлайн (локальный)", "Microsoft",
         "Войти через Microsoft", "Выйти",
         "Откройте %s и введите код: %s",
         "Ожидание подтверждения в браузере...",
         "Вы вошли как %s",
         "Ошибка входа Microsoft: %s",
         "Сначала войдите через Microsoft в Настройках",
         "Сессия Microsoft истекла — войдите снова",
        // ── Страницы и полировка (боковая панель) ──
        "Играть", "Версии", "FPS & Моды", "Консоль",
        "Поиск версий...", "Нет версий по фильтру.",
        "Все", "Релизы", "Снапшоты", "Старые Beta/Alpha", "Fabric",
        "релиз", "снапшот", "старая",
        "Источник:", "Лог лаунчера", "Вывод игры",
        "Обновить", "Автопрокрутка", "Пока пусто — запустите игру или вызовите ошибку, и вывод появится здесь.",
        "Extreme Potato / Max FPS",
        "Агрессивный профиль options.txt (рендер 6, симуляция 5,\nVSync выкл., плавное освещение выкл., частицы минимум,\nтени сущностей выкл., mipmap 0) + флаги потоков Java\n(-XX:ConcGCThreads=2 -XX:ParallelGCThreads=2) для i5-6300U.",
        "Скачивается с Modrinth — если сборки под версию нет, мод просто пропускается.",
        "Управление",
    };
    return L;
}

static const L10nB& l10n_b_en() {
    static const L10nB B{
        "Instances", "Wardrobe",
        "Account & Profile", "Version, Loader & RAM",
        "Select", "Duplicate", "Repair Files", "Open Folder",
        "Repairing %s...", "Repair complete: %s", "Duplicated: %s", "No instances yet.",
        "ACTIVE",
        "Loader:",
        "1.21.11 Ultra FPS Boost", "Installed Mods", "No mods installed yet.",
        "Resource Packs", "No resource packs installed.",
        "Skin & Cape", "Load Skin...", "Reset to Steve", "Open Skin Folder",
        "Custom .png skin (64x64 or 64x32) for offline play.",
        "Skin loaded: %s", "Invalid skin file (need a 64x64 or 64x32 PNG)",
        "Copy Log", "Clear", "Log copied to clipboard",
        "Java Path", "Empty = auto-detect (a per-instance path wins)", "Auto",
        "Java VM Flags (base G1GC profile)",
        "Applied on every launch. Extreme Potato also adds -XX:ConcGCThreads=2 -XX:ParallelGCThreads=2.",
        "UI Sounds", "Volume",
        "Exit when the game starts (0 MB while playing)",
        "Off = minimize the launcher and restore it when the game closes.",
        "Customize",
        "Background", "Live Wallpaper", "Wallpaper", "Import .mp4 Wallpaper",
        "No .mp4 files in backgrounds/ — procedural meadow active",
        "Procedural Meadow (built-in)", "Background Dimming", "Card Opacity",
        "UI Accent Color & Theme",
        "CreatorSS Emerald", "Crimson Red", "Cyan Shader", "Midnight Purple", "Classic Stone",
        "Typography & Accessibility", "Font", "Modern Geometric", "Minecraft Pixel-Style",
        "UI Scale", "High-Contrast Borders", "Reduce Motion",
        "Fullscreen (F11)", "Exit Fullscreen (F11)",
    };
    return B;
}

static const L10nB& l10n_b_ru() {
    static const L10nB B{
        "Инстансы", "Гардероб",
        "Аккаунт и профиль", "Версия, загрузчик и ОЗУ",
        "Выбрать", "Дублировать", "Починить файлы", "Открыть папку",
        "Починка %s...", "Починка завершена: %s", "Создано копий: %s", "Инстансов пока нет.",
        "АКТИВЕН",
        "Загрузчик:",
        "1.21.11 Ultra FPS Буст", "Установленные моды", "Модов пока нет.",
        "Ресурспаки", "Ресурспаков пока нет.",
        "Скин и плащ", "Загрузить скин...", "Вернуть Стива", "Открыть папку скина",
        "Свой .png скин (64x64 или 64x32) для оффлайн-игры.",
        "Скин загружен: %s", "Неверный файл скина (нужен PNG 64x64 или 64x32)",
        "Копировать лог", "Очистить", "Лог скопирован в буфер обмена",
        "Путь к Java", "Пусто = авто-определение (путь инстанса важнее)", "Авто",
        "Флаги Java VM (базовый профиль G1GC)",
        "Применяются при каждом запуске. Extreme Potato добавляет -XX:ConcGCThreads=2 -XX:ParallelGCThreads=2.",
        "Звуки интерфейса", "Громкость",
        "Выходить при старте игры (0 МБ во время игры)",
        "Выкл = свернуть лаунчер и вернуть, когда игра закроется.",
        "Оформление",
        "Фон", "Живые обои", "Обои", "Импорт .mp4 обоев",
        "Нет .mp4 в backgrounds/ — активна процедурная поляна",
        "Процедурная поляна (встроенная)", "Затемнение фона", "Прозрачность карточек",
        "Акцентный цвет интерфейса",
        "Изумруд CreatorSS", "Алый красный", "Бирюзовый шейдер", "Полночный фиолетовый", "Классический камень",
        "Типографика и доступность", "Шрифт", "Современный геометрический", "Пиксельный стиль Minecraft",
        "Масштаб интерфейса", "Контрастные границы", "Меньше анимации",
        "Полный экран (F11)", "Выйти из полного экрана (F11)",
    };
    return B;
}

const L10nB& Launcher::tr2() const {
    return lang_ == UiLang::Ru ? l10n_b_ru() : l10n_b_en();
}
 
static Launcher* g_active_launcher = nullptr;
 
static const char* ru_stage(const char* stage) {
    static const std::map<std::string, const char*> M = {
        {"Version metadata...", "Метаданные версии..."},
        {"Downloading client...", "Скачивание клиента..."},
        {"Libraries", "Библиотеки"},
        {"Assets", "Ассеты"},
        {"Mods", "Моды"},
        {"Natives...", "Нативные библиотеки..."},
        {"Done", "Готово"},
        {"Installing Fabric...", "Установка Fabric..."},
        {"Fabric installed", "Fabric установлена"},
        {"Installing Quilt...", "Установка Quilt..."},
        {"Quilt installed", "Quilt установлен"},
        {"Installing NeoForge...", "Установка NeoForge..."},
        {"NeoForge installed", "NeoForge установлен"},
    };
    auto it = M.find(stage);
    return it != M.end() ? it->second : stage;
}
 
static void installer_progress_cb(size_t bytes_done, size_t bytes_total,
                                  const char* stage, void* ) {
    if (!g_active_launcher) return;
    const char* s = (g_active_launcher->ui_lang() == UiLang::Ru) ? ru_stage(stage) : stage;
    float pr;
    if (bytes_total > 0)
        pr = MinecraftInstaller::bar_percent(bytes_done, bytes_total) / 100.f;
    else
        pr = static_cast<float>(bytes_done) / 100.f;
    g_active_launcher->set_status(s, pr);
}
 
Launcher::Launcher() {
    glfwSetErrorCallback([](int err, const char* desc) {
        LOG_ERROR("GLFW error " << err << ": " << desc);
    });
 
    if (!glfwInit()) {
        throw std::runtime_error("GLFW init failed");
    }
}
 
Launcher::~Launcher() {
    wallpaper::shutdown();                  // GL + decode thread (context alive)
    MinecraftInstaller::request_cancel();
    msa_cancel_ = true;
    if (msa_thread_.joinable()) msa_thread_.join();
    if (reload_thread_.joinable()) reload_thread_.join();
    if (worker_.joinable()) worker_.join();
    if (aux_thread_.joinable()) aux_thread_.join();
    if (watcher_.joinable()) watcher_.detach();   // self-contained (global flag only)
    g_active_launcher = nullptr;

    if (window_) {
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();
        glfwDestroyWindow(window_);
    }
    glfwTerminate();
}
 
void Launcher::init() {
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
#ifdef __APPLE__
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
#endif
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    // Standard Windows behaviour: open maximized; the titlebar keeps the
    // usual minimize/maximize buttons and F11 toggles borderless fullscreen.
    glfwWindowHint(GLFW_MAXIMIZED, GLFW_TRUE);

    window_ = glfwCreateWindow(900, 600, "CreatorSS", nullptr, nullptr);
    if (!window_) throw std::runtime_error("GLFW window creation failed");
    // Нижняя граница — чтобы элементы не наезжали друг на друга; сверху
    // ограничений нет, высота подстраивается под содержимое по мере
    // реального изменения контента (см. draw_ui()).
    // Sidebar + hero card need room; content pages scroll internally, so
    // the window never auto-resizes and can't produce layout overlap.
    glfwSetWindowSizeLimits(window_, 760, 480, GLFW_DONT_CARE, GLFW_DONT_CARE);

    glfwMakeContextCurrent(window_);
    glfwSwapInterval(1);

    // Crisp DPI-aware fonts: size the UI font from the monitor content
    // scale and rebuild it if the window moves to a different-DPI display.
    g_active_launcher = this;
    float scale_x = 1.0f, scale_y = 1.0f;
    glfwGetWindowContentScale(window_, &scale_x, &scale_y);
    // Settings must load BEFORE the font atlas build (font_style_) and
    // before the wallpaper block below (saved mp4 / dim / on-off toggle).
    load_settings();
    setup_imgui(std::max(scale_x, scale_y));

    // ── Live .mp4 wallpaper engine (GL context is current) ────────────────
    // Auto-load backgrounds/default.mp4 when present; a file that vanished
    // from disk falls back to the built-in procedural shader-meadow.
    {
        std::error_code wcec;
        if (wallpaper_file_.empty()) {
            const auto files = wallpaper::list();
            if (std::find(files.begin(), files.end(), std::string("default.mp4")) !=
                files.end())
                wallpaper_file_ = "default.mp4";
        } else if (!std::filesystem::exists(
                       wallpaper::backgrounds_dir() / wallpaper_file_, wcec)) {
            wallpaper_file_.clear();
        }
        wallpaper::init();
        wallpaper::set_dim(wall_dim_);
        wallpaper::set_enabled(wallpaper_on_);
        wallpaper::set_source(wallpaper_file_);
    }

    // ── Automatic self-updater: async VERSION check (never blocks startup) ─
    updater::start_check();
    glfwSetWindowContentScaleCallback(window_, [](GLFWwindow*, float sx, float sy) {
        if (g_active_launcher) g_active_launcher->handle_content_scale(sx, sy);
    });
    ui_sounds::init();
    ui_sounds::set_enabled(ui_sounds_on_);
    ui_sounds::set_volume(ui_volume_);
 
    LOG_INFO("Initializing version manager...");
    std::error_code ec;
    fs::create_directories(launcher_paths::launcher_dir(), ec);
    release_versions_ = VersionManager::get_release_versions();
    const bool refreshManifest =
        release_versions_.empty() || !VersionManager::is_manifest_cache_fresh();
 
    if (!release_versions_.empty()) {
        if (config_.selected_version.empty() ||
            std::find(release_versions_.begin(), release_versions_.end(),
                      config_.selected_version) == release_versions_.end()) {
            config_.selected_version = release_versions_[0];
        }
        if (version_supports_fabric(config_.selected_version)) {
            config_.mod_loader = preferred_mod_loader_;
        } else {
            config_.mod_loader = ModLoader::Vanilla;
        }
    } else {
        LOG_WARN("No cached release versions; loading manifest in background");
    }
 
    config_.memory_mb = RAM_OPTIONS[memory_index_];
    if (refreshManifest) {
        reload_versions();
    } else {
        LOG_INFO("Manifest cache is fresh, skipping download");
        set_status(tr().ready, 0.0f);
    }

    instance_manager_.load_all(launcher_paths::instances_dir());
    Instance* inst = instance_manager_.get_selected();
    if (!inst) {
        std::string seed_v = config_.selected_version.empty() ? "1.20.1" : config_.selected_version;
        inst = instance_manager_.create("default", seed_v, seed_v, config_.mod_loader);
        if (inst) {
            inst->memory_mb = RAM_OPTIONS[memory_index_];
            inst->nickname = nickname_buf_;
            inst->save();
        }
    }
    if (inst) {
        config_.selected_version = inst->mc_version;
        config_.mod_loader = inst->mod_loader;
        config_.memory_mb = inst->memory_mb;
    }
}
 
// Decode an embedded brand font and hand it to the atlas (the atlas owns
// the IM_ALLOC'd buffer). Returns nullptr only if the blob is truncated.
static ImFont* add_embedded_font(ImFontAtlas* atlas, int style, float px) {
    const char* b64 = (style == 1) ? embedded_fonts::pixelify_b64()
                                   : embedded_fonts::poppins_b64();
    size_t n = 0;
    unsigned char* data = embedded_fonts::b64_decode(b64, &n);
    if (!data || n < 64) return nullptr;
    return atlas->AddFontFromMemoryTTF(data, (int)n, px, nullptr,
                                       atlas->GetGlyphRangesCyrillic());
}

void Launcher::setup_imgui(float dpi_scale) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();

    // [CreatorSS] theme: generous padding, rounded cards (8f windows / 6f
    // inputs), crisp hairline borders — deep charcoal + slate + crimson.
    using namespace ui_polish;
    style.WindowPadding     = ImVec2(14, 14);
    style.FramePadding      = ImVec2(10, 7);
    style.ItemSpacing       = ImVec2(10, 8);
    style.ItemInnerSpacing   = ImVec2(8, 6);
    style.WindowRounding    = 8.0f;
    style.ChildRounding     = 8.0f;
    style.FrameRounding     = 6.0f;
    style.PopupRounding     = 8.0f;
    style.ScrollbarRounding = 8.0f;
    style.GrabRounding      = 6.0f;
    style.TabRounding       = 6.0f;
    style.WindowBorderSize  = 0.0f;
    style.ChildBorderSize   = 1.0f;
    style.PopupBorderSize   = 1.0f;
    style.FrameBorderSize   = 0.0f;
    style.WindowMenuButtonPosition = ImGuiDir_None;
    style.ScrollbarSize     = 14.0f;

    ImVec4* c = style.Colors;
    c[ImGuiCol_Text]                 = kText;
    c[ImGuiCol_TextDisabled]         = kMuted;
    c[ImGuiCol_WindowBg]             = kBg;
    c[ImGuiCol_ChildBg]              = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg]              = ImVec4(kCard.x, kCard.y, kCard.z, 0.98f);
    c[ImGuiCol_Border]               = kBorder;
    c[ImGuiCol_BorderShadow]         = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg]              = kCard;
    c[ImGuiCol_FrameBgHovered]       = kCardHover;
    c[ImGuiCol_FrameBgActive]        = kCardActive;
    c[ImGuiCol_TitleBg]              = kBg;
    c[ImGuiCol_TitleBgActive]        = kBg;
    c[ImGuiCol_MenuBarBg]            = kCard;
    c[ImGuiCol_ScrollbarBg]          = ImVec4(kBg.x, kBg.y, kBg.z, 0.60f);
    c[ImGuiCol_ScrollbarGrab]        = ImVec4(0.30f, 0.31f, 0.35f, 1.0f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.38f, 0.40f, 0.45f, 1.0f);
    c[ImGuiCol_ScrollbarGrabActive]  = ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.85f);
    c[ImGuiCol_CheckMark]            = kAccentHi;
    c[ImGuiCol_SliderGrab]           = kAccent;
    c[ImGuiCol_SliderGrabActive]     = kAccentHi;
    c[ImGuiCol_Button]               = kCard;
    c[ImGuiCol_ButtonHovered]        = kCardHover;
    c[ImGuiCol_ButtonActive]         = kCardActive;
    c[ImGuiCol_Header]               = ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.35f);
    c[ImGuiCol_HeaderHovered]        = ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.55f);
    c[ImGuiCol_HeaderActive]         = kAccent;
    c[ImGuiCol_Separator]            = ImVec4(kMuted.x, kMuted.y, kMuted.z, 0.25f);
    c[ImGuiCol_SeparatorHovered]     = ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.60f);
    c[ImGuiCol_SeparatorActive]      = kAccent;
    c[ImGuiCol_ResizeGrip]           = ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.20f);
    c[ImGuiCol_ResizeGripHovered]    = ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.50f);
    c[ImGuiCol_ResizeGripActive]     = kAccent;
    c[ImGuiCol_PlotHistogram]        = kAccent;
    c[ImGuiCol_PlotHistogramHovered] = kAccentHi;
    c[ImGuiCol_DragDropTarget]       = kAccentHi;
    c[ImGuiCol_NavCursor]            = kAccentHi;
    c[ImGuiCol_ModalWindowDimBg]     = ImVec4(0, 0, 0, 0.55f);

    // Font: sized in physical pixels from the content scale so text stays
    // crisp on high-DPI displays (no blurry FontGlobalScale stretching).
    ImFont* font = nullptr;
    static const char* kFontCandidates[] = {
#ifdef _WIN32
        "C:\\Windows\\Fonts\\segoeui.ttf",
        "C:\\Windows\\Fonts\\arial.ttf",
#else
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
#endif
    };
    const float font_px = std::round(18.0f * dpi_scale);
    font = add_embedded_font(io.Fonts, font_style_, font_px);
    if (font) {
        font_path_ = (font_style_ == 1) ? "embedded:pixel" : "embedded:modern";
        font_scale_ = dpi_scale;
        LOG_INFO("UI font: embedded "
                 << (font_style_ == 1 ? "PixelifySans" : "Poppins-Regular")
                 << " (" << font_px << " px)");
    }
    for (const char* path : kFontCandidates) {
        if (font) break;   // embedded won — keep the system file as fallback only
        if (FILE* f = fopen(path, "rb")) {
            fclose(f);
            font = io.Fonts->AddFontFromFileTTF(path, font_px, nullptr,
                                                io.Fonts->GetGlyphRangesCyrillic());
            if (font) {
                font_path_ = path;
                font_scale_ = dpi_scale;
                LOG_INFO("UI font loaded: " << path << " (" << font_px << " px)");
                break;
            }
        }
    }
    if (!font) {
        io.Fonts->AddFontDefault();
        font_path_.clear();
        LOG_WARN(l10n_ru().font_warning);
    }

    ImGui_ImplGlfw_InitForOpenGL(window_, true);
    install_smooth_scroll(window_);
    ImGui_ImplOpenGL3_Init("#version 330");
}

// Rebuild the font atlas at a new DPI (window moved to another monitor).
// The OpenGL backend uses a dynamic font atlas (RendererHasTextures), so
// the texture is re-uploaded automatically on the next frame.
void Launcher::rebuild_font(float dpi_scale) {
    if (font_path_.empty()) return;
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    const float font_px = std::round(18.0f * dpi_scale);
    ImFont* f = nullptr;
    if (font_path_ == "embedded:modern")
        f = add_embedded_font(io.Fonts, 0, font_px);
    else if (font_path_ == "embedded:pixel")
        f = add_embedded_font(io.Fonts, 1, font_px);
    else
        f = io.Fonts->AddFontFromFileTTF(font_path_.c_str(), font_px, nullptr,
                                         io.Fonts->GetGlyphRangesCyrillic());
    if (f) {
        font_scale_ = dpi_scale;
        LOG_INFO("UI font rebuilt at " << font_px << " px (content scale "
                 << dpi_scale << ")");
    } else {
        io.Fonts->AddFontDefault();
        font_path_.clear();
    }
}

void Launcher::handle_content_scale(float sx, float sy) {
    const float scale = std::max(sx, sy);
    if (font_path_.empty()) return;
    if (std::fabs(scale - font_scale_) < 0.05f) return;
    rebuild_font(scale);
}
 
// Set by the game-exit watcher (self-contained thread — never touches
// Launcher members so it can safely outlive a manual window close).
static std::atomic<bool> g_game_exited{false};

// Windowed <-> borderless fullscreen via glfwSetWindowMonitor — the Win32
// backend swaps the window onto the monitor's video mode without a frame
// resize, so the switch feels smooth. Windowed geometry is restored exactly.
void Launcher::toggle_fullscreen() {
    if (glfwGetWindowAttrib(window_, GLFW_ICONIFIED))
        glfwRestoreWindow(window_);
    if (fullscreen_) {
        fullscreen_ = false;
        glfwSetWindowMonitor(window_, nullptr, win_restore_x_, win_restore_y_,
                             win_restore_w_, win_restore_h_, GLFW_DONT_CARE);
    } else {
        glfwGetWindowPos(window_, &win_restore_x_, &win_restore_y_);
        glfwGetWindowSize(window_, &win_restore_w_, &win_restore_h_);
        GLFWmonitor* mon = glfwGetWindowMonitor(window_);
        if (!mon) mon = glfwGetPrimaryMonitor();
        const GLFWvidmode* mode = glfwGetVideoMode(mon);
        if (!mode) return;
        fullscreen_ = true;
        glfwSetWindowMonitor(window_, mon, 0, 0, mode->width, mode->height,
                             mode->refreshRate);
    }
}

void Launcher::render() {
    // [CreatorSS] Live-wallpaper pause rule (runs before any early return so
    // a hidden window also keeps the decoder asleep): decode + animate only
    // while the window is visible, focused, un-minimized and not on its way
    // out for a game launch — zero CPU overhead inside Minecraft.
    const bool win_visible   = glfwGetWindowAttrib(window_, GLFW_VISIBLE) != 0;
    const bool win_focused   = glfwGetWindowAttrib(window_, GLFW_FOCUSED) != 0;
    const bool win_iconified = glfwGetWindowAttrib(window_, GLFW_ICONIFIED) != 0;
    const bool win_pending_hide =
        hide_window_requested_.load(std::memory_order_relaxed) ||
        iconify_window_requested_.load(std::memory_order_relaxed);
    const bool wall_focus = wallpaper_on_ && win_visible && win_focused &&
                            !win_iconified && !win_pending_hide;
    wallpaper::set_playing(wall_focus);

    // [CreatorSS] Idle-CPU gate: while nothing is animating or downloading,
    // block on GLFW events instead of polling at full frame rate — idle
    // CPU stays near 0% and input still wakes the loop instantly. An
    // animating wallpaper (video playing / meadow in focus) counts as busy.
    const bool busy = is_working.load(std::memory_order_relaxed) ||
                      ui_anim_active_ ||
                      reload_requested_.load(std::memory_order_relaxed) ||
                      reload_ready_.load(std::memory_order_relaxed) ||
                      msa_state_.load(std::memory_order_relaxed) == 1 ||
                      (wall_focus && wallpaper::animating());
    if (busy) glfwPollEvents();
    else glfwWaitEventsTimeout(0.1);

    // F11 — edge-triggered borderless fullscreen (works while typing too,
    // no ImGui accelerator involved).
    {
        const bool down = glfwGetKey(window_, GLFW_KEY_F11) == GLFW_PRESS;
        if (down && !f11_down_) {
            toggle_fullscreen();
            ui_sounds::play_click();   // header/Settings buttons use the
        }                             // global click handler instead
        f11_down_ = down;
    }

    if (hide_window_requested_.exchange(false)) {
        glfwHideWindow(window_);
    }
    if (iconify_window_requested_.exchange(false)) {
        glfwIconifyWindow(window_);
    }
    if (show_window_requested_.exchange(false) || g_game_exited.exchange(false)) {
        glfwShowWindow(window_);
        glfwRestoreWindow(window_);   // undo iconify (no-op if just hidden)
        glfwFocusWindow(window_);
    }

    if (glfwWindowShouldClose(window_)) {
        should_close_ = true;
        return;
    }

    if (!glfwGetWindowAttrib(window_, GLFW_VISIBLE)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        return;
    }

    if (reload_ready_.exchange(false)) {
        std::vector<std::string> fetched;
        bool failed = false;
        {
            std::lock_guard<std::mutex> lk(status_mutex_);
            fetched = std::move(versions_pending_);
            versions_pending_.clear();
            failed = versions_reload_failed_.load();
        }
        if (failed) {
            LOG_ERROR("Reload finished with no versions available");
        } else {
            release_versions_ = std::move(fetched);
            vb_dirty_ = true;   // version browser re-reads the manifest
            if (!release_versions_.empty() &&
                (config_.selected_version.empty() ||
                 std::find(release_versions_.begin(), release_versions_.end(),
                           config_.selected_version) == release_versions_.end())) {
                config_.selected_version = release_versions_[0];
            }
            LOG_INFO("Reload complete: " << release_versions_.size() << " versions");
        }
        set_status(tr().ready, 0.0f);
        reload_requested_ = false;
    }

    if (font_rebuild_requested_) {          // font Combo → apply between frames
        font_rebuild_requested_ = false;
        rebuild_font(font_scale_ > 0.0f ? font_scale_ : 1.0f);
    }
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
 
    draw_ui();
 
    ImGui::Render();
    int display_w, display_h;
    glfwGetFramebufferSize(window_, &display_w, &display_h);
    glViewport(0, 0, display_w, display_h);
    glClearColor(
        ((clear_color_ >> 0) & 0xFF) / 255.f,
        ((clear_color_ >> 8) & 0xFF) / 255.f,
        ((clear_color_ >> 16) & 0xFF) / 255.f,
        1.f
    );
    glClear(GL_COLOR_BUFFER_BIT);

    // Live .mp4 / procedural meadow — fullscreen background behind the UI.
    if (wallpaper_on_)
        wallpaper::render(display_w, display_h, ImGui::GetTime());

    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    glfwSwapBuffers(window_);
}
 
void Launcher::set_status(const std::string& text, float new_progress) {
    std::lock_guard<std::mutex> lk(status_mutex_);
    status_text = text;
    this->progress = new_progress;
}

double Launcher::download_speed_mbps() const {
    return MinecraftInstaller::g_download_speed_mbps.load(std::memory_order_relaxed);
}

int Launcher::download_eta_seconds() const {
    return MinecraftInstaller::g_download_eta_seconds.load(std::memory_order_relaxed);
}

bool Launcher::download_checking() const {
    return MinecraftInstaller::g_download_checking.load(std::memory_order_relaxed);
}
 
const L10n& Launcher::tr() const {
    return lang_ == UiLang::Ru ? l10n_ru() : l10n_en();
}
 
static fs::path settings_path() {
    return launcher_paths::launcher_dir() / "launcher_settings.json";
}
 
// The exact G1GC base profile shown in the JVM flags editor by default
// (mirrors java_launcher's getOptimizationFlags() baseline).
static const char* kDefaultJvmFlags =
    "-XX:+UseG1GC -XX:+ParallelRefProcEnabled -XX:MaxGCPauseMillis=50 "
    "-XX:+UnlockExperimentalVMOptions -XX:+DisableExplicitGC "
    "-XX:G1NewSizePercent=20 -XX:G1ReservePercent=20 "
    "-XX:InitiatingHeapOccupancyPercent=15";

bool Launcher::load_settings() {
    try {
        fs::path p = settings_path();
        if (!fs::exists(p)) return false;
        json j;
        std::ifstream f(p);
        f >> j;
 
        if (j.value("lang", "en") == "ru") lang_ = UiLang::Ru;
        std::string nick = j.value("nickname", std::string("Steve"));
 
        std::string clean = sanitize_nickname(nick);
        if (clean != nick) {
            LOG_INFO("Settings: nickname sanitized '" << nick
                     << "' -> '" << clean << "'");
            if (clean.empty()) clean = "Steve";
        }
        std::snprintf(nickname_buf_, sizeof(nickname_buf_), "%s", clean.c_str());
        // Default 3 = 3072 MB (3 GB) — the low-spec profile.
        memory_index_ = std::clamp(j.value("memory_index", 3), 0, RAM_OPTIONS_COUNT - 1);
        config_.selected_version = j.value("selected_version", std::string());
        config_.account_type = j.value("account_type", 0) == 1 ? 1 : 0;
        ultra_fps_checked_ = j.value("ultra_fps", true);
        extreme_potato_ = j.value("extreme_potato", false);
        config_.java_path = j.value("java_path", std::string());
        std::snprintf(java_path_buf_, sizeof(java_path_buf_), "%s",
                      config_.java_path.c_str());
        jvm_flags_ = j.value("jvm_flags", std::string());
        std::snprintf(jvm_flags_buf_, sizeof(jvm_flags_buf_), "%s",
                      jvm_flags_.empty() ? kDefaultJvmFlags : jvm_flags_.c_str());
        config_.jvm_flags = jvm_flags_;
        ui_sounds_on_ = j.value("ui_sounds", true);
        ui_volume_ = static_cast<float>(j.value("ui_volume", 0.7));
        exit_on_launch_ = j.value("exit_on_launch", true);
        config_.exit_on_launch = exit_on_launch_;
        wallpaper_on_   = j.value("wallpaper_on", true);
        wallpaper_file_ = j.value("wallpaper_file", std::string());
        wall_dim_       = j.value("wall_dim", 0.35f);
        if (wall_dim_ < 0.0f) wall_dim_ = 0.0f;
        if (wall_dim_ > 0.9f) wall_dim_ = 0.9f;
        bg_files_dirty_ = true;
        {
            const std::string hex = j.value("accent", std::string("#E11D48"));
            unsigned r = 0xE1, g = 0x11, b = 0x48;
            if (std::sscanf(hex.c_str(), "#%02x%02x%02x", &r, &g, &b) == 3) {
                accent_f_[0] = r / 255.0f;
                accent_f_[1] = g / 255.0f;
                accent_f_[2] = b / 255.0f;
            }
        }
        ui_scale_      = std::clamp(j.value("ui_scale", 1.0f), 0.85f, 1.30f);
        font_style_    = j.value("font_style", 0) ? 1 : 0;
        high_contrast_ = j.value("high_contrast", false);
        reduce_motion_ = j.value("reduce_motion", false);
        card_opacity_  = std::clamp(j.value("card_opacity", 0.76f), 0.55f, 1.0f);
        if (j.contains("ms") && j["ms"].is_object()) {
            const json& m = j["ms"];
            std::lock_guard<std::mutex> lk(msa_mutex_);
            ms_session_.refresh_token = m.value("refresh_token", std::string());
            ms_session_.mc_token = m.value("mc_token", std::string());
            ms_session_.mc_expires_at = m.value("mc_expires_at", static_cast<long long>(0));
            ms_session_.uuid = m.value("uuid", std::string());
            ms_session_.name = m.value("name", std::string());
            ms_signed_in_ = !ms_session_.refresh_token.empty() &&
                            !ms_session_.name.empty();
        }
        const int saved_loader = j.value("mod_loader", 0);
        if (saved_loader == static_cast<int>(ModLoader::Fabric) ||
            saved_loader == static_cast<int>(ModLoader::NeoForge) ||
            saved_loader == static_cast<int>(ModLoader::Quilt))
            preferred_mod_loader_ = static_cast<ModLoader>(saved_loader);
        // Exact MB when present (live slider); legacy files fall back to
        // the memory_index radio value.
        config_.memory_mb = std::clamp(j.value("memory_mb", RAM_OPTIONS[memory_index_]),
                                       512, 4096);
        LOG_INFO("Settings loaded: lang=" << j.value("lang", "en")
                 << ", nickname=" << nickname_buf_);
        if (clean != nick) save_settings();
        return true;
    } catch (const std::exception& e) {
        LOG_ERROR("Settings load failed: " << e.what());
        return false;
    }
}

void Launcher::reload_versions() {
    if (reload_requested_) return;
    reload_requested_ = true;
    reload_ready_ = false;
    set_status(tr().loading_versions, 0.0f);
    LOG_INFO("Manual manifest reload requested");

    const std::string ready_text = tr().ready;

    if (reload_thread_.joinable()) reload_thread_.join();
    reload_thread_ = std::thread([this, ready_text] {
        std::vector<std::string> fetched;
        bool ok = false;
        try {
            ok = VersionManager::fetch_and_cache_manifest();
            fetched = VersionManager::get_release_versions();
        } catch (const std::exception& e) {
            LOG_ERROR("Reload failed: " << e.what());
        }

        {
            std::lock_guard<std::mutex> lk(status_mutex_);
            versions_pending_ = std::move(fetched);
            versions_reload_failed_ = !ok || versions_pending_.empty();
            reload_ready_ = true;
        }
        set_status(ready_text, 0.0f);
    });
}
 
void Launcher::save_settings() const {
    std::lock_guard<std::mutex> sk(settings_mutex_);
    try {
        json j;
        j["lang"] = (lang_ == UiLang::Ru) ? "ru" : "en";
        j["nickname"] = std::string(nickname_buf_);
        j["memory_index"] = memory_index_;
        j["selected_version"] = config_.selected_version;
        j["mod_loader"]       = static_cast<int>(preferred_mod_loader_);
        j["account_type"]     = config_.account_type;
        j["ultra_fps"]        = ultra_fps_checked_;
        j["extreme_potato"]    = extreme_potato_;
        j["memory_mb"]         = config_.memory_mb;
        j["java_path"]         = config_.java_path;
        j["jvm_flags"]         = jvm_flags_;
        j["ui_sounds"]         = ui_sounds_on_;
        j["ui_volume"]         = ui_volume_;
        j["exit_on_launch"]    = exit_on_launch_;
        j["wallpaper_on"]       = wallpaper_on_;
        j["wallpaper_file"]     = wallpaper_file_;
        j["wall_dim"]           = wall_dim_;
        {
            char hexbuf[8];
            std::snprintf(hexbuf, sizeof(hexbuf), "#%02X%02X%02X",
                          (int)(accent_f_[0] * 255.0f + 0.5f),
                          (int)(accent_f_[1] * 255.0f + 0.5f),
                          (int)(accent_f_[2] * 255.0f + 0.5f));
            j["accent"] = hexbuf;
        }
        j["ui_scale"]      = ui_scale_;
        j["font_style"]    = font_style_;
        j["high_contrast"] = high_contrast_;
        j["reduce_motion"] = reduce_motion_;
        j["card_opacity"]  = card_opacity_;
        {
            std::lock_guard<std::mutex> lk(msa_mutex_);
            if (ms_signed_in_ && !ms_session_.refresh_token.empty()) {
                j["ms"]["refresh_token"]  = ms_session_.refresh_token;
                j["ms"]["mc_token"]       = ms_session_.mc_token;
                j["ms"]["mc_expires_at"]  = ms_session_.mc_expires_at;
                j["ms"]["uuid"]           = ms_session_.uuid;
                j["ms"]["name"]           = ms_session_.name;
            } else {
                j["ms"] = nullptr;
            }
        }
        fs::create_directories(settings_path().parent_path());
        std::ofstream f(settings_path());
        f << j.dump(2);
    } catch (const std::exception& e) {
        LOG_ERROR("Settings save failed: " << e.what());
    }
}
 
// ── Tab sidebar + content switch (7 pages, Minecraft Ore UI) ──────────────
// ── Small helpers for the pages block ─────────────────────────────────────
// path → UTF-8 std::string for JavaLauncher::open_url().
static std::string u8s(const fs::path& p) {
    const auto u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

// Log line colors for the Console page.
static ImVec4 console_line_color(const std::string& l) {
    if (l.find("[ERROR]") != std::string::npos ||
        l.find("/ERROR]") != std::string::npos ||
        l.find("FATAL") != std::string::npos)
        return ImVec4(1.0f, 0.42f, 0.42f, 1.0f);
    if (l.find("[WARN ]") != std::string::npos ||
        l.find("/WARN]") != std::string::npos)
        return ImVec4(0.94f, 0.71f, 0.16f, 1.0f);
    if (l.find("[DEBUG]") != std::string::npos ||
        l.find("/DEBUG]") != std::string::npos)
        return ImVec4(0.54f, 0.56f, 0.62f, 1.0f);
    return ui_polish::kText;
}

// ── Tab sidebar + content switch (7 pages, Minecraft Ore UI) ──────────────
// Voxel-style 7×7 pixel icons for the sidebar tabs (drawn as 2px blocks →
// a crisp 14×14 glyph in the launcher's Minecraft look).
static void draw_sidebar_icon(int tab, const ImVec2& pos, ImU32 col) {
    static const char* kIcons[8][7] = {
        // 0 Play — right-pointing arrow
        { "X......", "XX.....", "XXX....", "XXXX...", "XXX....", "XX.....", "X......" },
        // 1 Instances — 2×2 grid of blocks
        { "XX..XX.", "XX..XX.", ".......", ".......", "XX..XX.", "XX..XX.", "......." },
        // 2 Versions — stacked layers
        { ".XXXXX.", ".......", "XXXXXXX", ".......", ".XXXXX.", ".......", "XXXXXXX" },
        // 3 FPS — rising bar chart
        { "....XX.", "....XX.", "..X.XX.", "..X.XX.", ".XX.XX.", ".XX.XX.", "XXXXXXX" },
        // 4 Wardrobe — chest with latch
        { ".......", "XXXXXXX", "X.....X", "X..X..X", "X.....X", "XXXXXXX", "......." },
        // 5 Console — prompt ">_"
        { "X......", "XX.....", "X.X....", "X..X...", "X.X....", "XX.....", "XXXXXX." },
        // 6 Customize — two sliders
        { "..X....", "XXXXXXX", "..X....", ".......", ".....X.", "XXXXXXX", ".....X." },
        // 7 Settings — hex nut
        { "..XXX..", ".XXXXX.", "XXXXXXX", "XXX.XXX", "XXXXXXX", ".XXXXX.", "..XXX.." },
    };
    if (tab < 0 || tab > 7) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int r = 0; r < 7; ++r) {
        const char* row = kIcons[tab][r];
        for (int c = 0; c < 7 && row[c] != '\0'; ++c) {
            if (row[c] != 'X') continue;
            dl->AddRectFilled(ImVec2(pos.x + c * 2.0f, pos.y + r * 2.0f),
                              ImVec2(pos.x + (c + 1) * 2.0f, pos.y + (r + 1) * 2.0f),
                              col);
        }
    }
}

void Launcher::draw_ui() {
    using namespace ui_polish;
    const L10n& L = tr();
    const L10nB& B = tr2();

    g_ui_anim = false;   // pages re-raise every frame they animate
    g_ss.reg = false;

    // ── Customize state → live theme (smooth, per-frame) ──────────────────
    set_accent(ImVec4(accent_f_[0], accent_f_[1], accent_f_[2], 1.0f));
    update_theme(ImGui::GetIO().DeltaTime, reduce_motion_);
    g_high_contrast = high_contrast_;
    g_reduce_motion = reduce_motion_;
    g_card_opacity = card_opacity_;
    wallpaper::set_reduce_motion(reduce_motion_);
    apply_accent_style(ImGui::GetStyle());
    ImGui::GetStyle().FontScaleMain = ui_scale_;   // 85% .. 130%

    // The main window fills the GLFW client area; every page below lays
    // itself out from the space actually available each frame.
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize, ImGuiCond_Always);
    // Wallpaper on → the root window is a barely-tinted pane so the video /
    // meadow shows through between the frosted cards.
    ImGui::PushStyleColor(ImGuiCol_WindowBg,
        wallpaper_on_ ? ImVec4(kBg.x, kBg.y, kBg.z, 0.15f) : kBg);
    ImGui::Begin("##launcher_main", nullptr,
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();

    // ── Self-update banner: "Update Available! Click to Auto-Update" ──────
    {
        const updater::State ust = updater::state();
        if (ust == updater::State::UpdateAvailable ||
            ust == updater::State::Downloading ||
            ust == updater::State::Ready ||
            ust == updater::State::Failed) {
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float w = ImGui::GetContentRegionAvail().x;
            const float h = 44.0f;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 q(p.x + w, p.y + h);
            // Accent strip with a darker lip — reads as a live status bar.
            dl->AddRectFilled(p, q, ImGui::GetColorU32(
                ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.92f)), 6.0f);
            dl->AddRectFilled(ImVec2(p.x, q.y - 4.0f), q,
                              ImGui::GetColorU32(kAccentDk), 6.0f);
            std::string txt;
            if (ust == updater::State::Downloading) {
                char buf[96];
                std::snprintf(buf, sizeof(buf), "Downloading update... %.0f%%",
                              updater::progress() * 100.0);
                txt = buf;
            } else if (ust == updater::State::Ready) {
                txt = "Update staged — restarting...";
            } else if (ust == updater::State::Failed) {
                txt = "Update failed — click to retry";
            } else {
                txt = "Update Available! Click to Auto-Update  (v" +
                      updater::latest_version() + ")";
            }
            dl->AddText(ImVec2(p.x + 14.0f, p.y + (h - 15.0f) * 0.5f),
                        IM_COL32(255, 255, 255, 255), txt.c_str());
            if (ust == updater::State::Downloading) {
                dl->AddRectFilled(
                    ImVec2(p.x + w - 120.0f, p.y + h * 0.5f - 4.0f),
                    ImVec2(p.x + w - 14.0f, p.y + h * 0.5f + 4.0f),
                    IM_COL32(255, 255, 255, 90), 4.0f);
                dl->AddRectFilled(
                    ImVec2(p.x + w - 120.0f, p.y + h * 0.5f - 4.0f),
                    ImVec2(p.x + w - 120.0f +
                               106.0f * (float)updater::progress(),
                           p.y + h * 0.5f + 4.0f),
                    IM_COL32(255, 255, 255, 235), 4.0f);
            }
            ImGui::Dummy(ImVec2(w, h + 8.0f));
            const bool hot = ImGui::IsMouseHoveringRect(p, q);
            static bool hot_prev = false;   // one tick per hover entry
            const bool clickable = ust != updater::State::Downloading &&
                                  ust != updater::State::Ready;
            if (clickable && hot && !hot_prev) ui_sounds::play_hover();
            hot_prev = hot;
            if (clickable && hot &&
                ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                ui_sounds::play_click();
                updater::start_update();
            }
            if (ust == updater::State::Ready)
                should_close_ = true;      // bat relaunches the new exe
        }
    }

    // ── Top-right header bar: borderless fullscreen toggle (F11) ────────
    {
        const ImVec2 row0 = ImGui::GetCursorPos();
        const std::string fs_lab =
            fullscreen_ ? B.fullscreen_off : B.fullscreen_on;
        const float btn_w = ImGui::CalcTextSize(fs_lab.c_str()).x + 34.0f;
        const float btn_h = 26.0f;
        ImGui::SetCursorPos(
            ImVec2(row0.x + ImGui::GetContentRegionAvail().x - btn_w, row0.y));
        const McPalette pal = fullscreen_ ? mc_active() : mc_secondary();
        if (MinecraftButton(fs_lab.c_str(), ImVec2(btn_w, btn_h), pal,
                            /*hover_tick=*/true, /*text_scale=*/0.92f))
            toggle_fullscreen();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Borderless fullscreen on this monitor (F11)");
        ImGui::SetCursorPos(ImVec2(row0.x, row0.y + btn_h + 8.0f));
    }

    // ── Left sidebar ─────────────────────────────────────────────────────
    const float side_w = 184.0f;
    // Frosted glass panel — same rgba(15,18,24) treatment as the cards.
    ImGui::PushStyleColor(ImGuiCol_ChildBg,
                          ImVec4(kFrost.x, kFrost.y, kFrost.z, g_card_opacity));
    ImGui::BeginChild("##sidebar", ImVec2(side_w, 0), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    {
        ImGui::PushStyleColor(ImGuiCol_Text, kAccent);
        ImGui::TextUnformatted("CreatorSS");
        ImGui::PopStyleColor();
        ImGui::TextDisabled("LAUNCHER");
        ImGui::Dummy(ImVec2(0, 8));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0, 8));

        // Eight dedicated tabs — active ones wear the accent Ore bevel.
        const char* labels[8] = {
            L.tab_play.c_str(),    B.tab_instances.c_str(), L.tab_versions.c_str(),
            L.tab_fps.c_str(),     B.tab_wardrobe.c_str(),  L.tab_console.c_str(),
            B.tab_customize.c_str(), L.settings.c_str()};
        for (int i = 0; i < 8; ++i) {
            const bool sel = (page_ == static_cast<UiPage>(i));
            const McPalette pal = sel ? mc_active() : mc_secondary();
            const ImVec2 bp = ImGui::GetCursorScreenPos();
            if (MinecraftButton(labels[i], ImVec2(-FLT_MIN, 38), pal, /*hover_tick=*/true))
                page_ = static_cast<UiPage>(i);
            // Voxel pixel icon pinned to the button's left edge.
            const ImU32 icol = ImGui::GetColorU32(
                sel ? kText : ImVec4(kMuted.x, kMuted.y, kMuted.z, 0.95f));
            draw_sidebar_icon(i, ImVec2(bp.x + 9.0f, bp.y + 12.0f), icol);
            if (i < 7) ImGui::Dummy(ImVec2(0, 5));   // even rhythm
        }

        ImGui::Dummy(ImVec2(0, 10));
        ImGui::Separator();
        ImGui::TextDisabled("v%s", APP_VERSION);
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();   // frosted sidebar glass

    // Hairline separator between sidebar and content.
    ImGui::SameLine(0, 10);
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 wp = ImGui::GetWindowPos();
        const ImVec2 ws = ImGui::GetWindowSize();
        const float x = ImGui::GetCursorScreenPos().x - 5.0f;
        dl->AddLine(ImVec2(x, wp.y + 4.0f), ImVec2(x, wp.y + ws.y - 4.0f),
                    ImGui::GetColorU32(kBorder), 1.0f);
    }

    // ── Content pages ────────────────────────────────────────────────────
    ImGui::BeginChild("##content", ImVec2(0, 0));
    switch (page_) {
        case UiPage::Play:      draw_play_page(L, B);      break;
        case UiPage::Instances: draw_instances_page(L, B); break;
        case UiPage::Versions:  draw_versions_page(L, B);  break;
        case UiPage::Fps:       draw_fps_page(L, B);       break;
        case UiPage::Wardrobe:  draw_wardrobe_page(L, B);  break;
        case UiPage::Console:   draw_console_page(L, B);   break;
        case UiPage::Customize: draw_customize_page(L, B); break;
        case UiPage::Settings:  draw_settings_page(L, B);  break;
    }
    ImGui::EndChild();

    // One crisp click for every button / checkbox / combo / toggle in the UI
    // (real items only — clicking empty background stays silent).
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        ImGui::IsAnyItemHovered() &&
        ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow |
                               ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
        ui_sounds::play_click();

    ImGui::End();

    // Idle-CPU gate: only keep polling while something is actually moving
    // (eased hover, smooth scroll, an open popup). render() then blocks on
    // glfwWaitEventsTimeout otherwise — ~0% CPU until the user touches it.
    const bool any_popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup);
    ui_anim_active_ = g_ui_anim || any_popup || ImGui::IsAnyItemActive();
    g_ss.popup_last = any_popup;
}

// ── Helper: loader display name ───────────────────────────────────────────
static const char* loader_str(ModLoader l) {
    switch (l) {
        case ModLoader::Fabric:   return "Fabric";
        case ModLoader::Forge:    return "Forge";
        case ModLoader::Quilt:    return "Quilt";
        case ModLoader::NeoForge: return "NeoForge";
        default:                  return "Vanilla";
    }
}

// ═══════════════════════════════════════════════════════════════════════
// PLAY — hero (account, instance/version, RAM, emerald PLAY) + progress
// ═══════════════════════════════════════════════════════════════════════
void Launcher::draw_play_page(const L10n& L, const L10nB& B) {
    using namespace ui_polish;
    const ImGuiStyle& st = ImGui::GetStyle();
    panel_indent();
    page_title(L.tab_play.c_str());
    draw_banner("CreatorSS");
    ImGui::Dummy(ImVec2(0, 10));

    // ── Loader support gates (shared: right column + launch options) ────
    const bool fabric_ok = version_supports_fabric(config_.selected_version);
    const bool forge_ok = version_supports_forge(config_.selected_version);
    const bool quilt_ok = version_supports_quilt(config_.selected_version);
    const bool neoforge_ok = version_supports_neoforge(config_.selected_version);
    const bool any_loader_ok = fabric_ok || forge_ok || quilt_ok || neoforge_ok;

    if (config_.mod_loader == ModLoader::Fabric && !fabric_ok)
        config_.mod_loader = ModLoader::Vanilla;
    if (config_.mod_loader == ModLoader::Forge && !forge_ok)
        config_.mod_loader = ModLoader::Vanilla;
    if (config_.mod_loader == ModLoader::Quilt && !quilt_ok)
        config_.mod_loader = ModLoader::Vanilla;
    if (config_.mod_loader == ModLoader::NeoForge && !neoforge_ok)
        config_.mod_loader = ModLoader::Vanilla;

    // ── Two balanced columns: Account & Profile | Version, Loader & RAM ──
    const float half = row_item_width(2);
    const ImVec2 p0 = ImGui::GetCursorPos();

    // Right column first — it defines the height both columns share.
    ImGui::SetCursorPos(ImVec2(p0.x + half + st.ItemSpacing.x, p0.y));
    card_begin("##col_verload");
    {
        ImGui::TextDisabled("%s", B.hero_instance.c_str());
        ImGui::Separator();

        // ── Active instance row (full width, with create/delete modals) ──────
        Instance* cur_inst = instance_manager_.get_selected();
        std::string cur_name = cur_inst ? cur_inst->name : "\xE2\x80\x94";
        const float small_btn_w = ImGui::GetFrameHeight() * 1.6f;
        const float inst_reserved = 2.0f * (small_btn_w + st.ItemSpacing.x) + 12.0f;
        ImGui::SetNextItemWidth(std::max(200.0f, ImGui::GetContentRegionAvail().x - inst_reserved));
        if (ImGui::BeginCombo("##instance_combo", cur_name.c_str())) {
            for (const auto& up : instance_manager_.all()) {
                bool sel = (cur_inst == up.get());
                if (ImGui::Selectable(up->name.c_str(), sel)) {
                    instance_manager_.set_selected(up.get());
                    config_.selected_version = up->mc_version;
                    config_.mod_loader = up->mod_loader;
                    config_.memory_mb = up->memory_mb;
                    for (int i = 0; i < RAM_OPTIONS_COUNT; ++i)
                        if (RAM_OPTIONS[i] == up->memory_mb) { memory_index_ = i; break; }
                    save_settings();
                }
                if (sel) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImVec2 btn_size(small_btn_w, small_btn_w);
        ImGui::SameLine();
        if (MinecraftButton("+", btn_size, mc_secondary())) {
            std::snprintf(instance_name_buf_, sizeof(instance_name_buf_), "New Instance");
            ImGui::OpenPopup("Create Instance");
        }

        if (ImGui::BeginPopupModal("Create Instance", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::Text("Enter a name for the new instance:");
            ImGui::InputText("##inst_name", instance_name_buf_, sizeof(instance_name_buf_));

            std::string new_name(instance_name_buf_);
            bool invalid_chars = (new_name.find_first_of("\\/:*?\"<>|") != std::string::npos ||
                                  new_name == "." || new_name == "..");
            bool is_empty = new_name.empty();
            bool exists = (instance_manager_.find(new_name) != nullptr);

            if (is_empty) {
                ImGui::TextColored(kError, "Name cannot be empty");
            } else if (invalid_chars) {
                ImGui::TextColored(kError, "Name contains invalid characters (\\ / : * ? \" < > |)");
            } else if (exists) {
                ImGui::TextColored(kError, "Instance with this name already exists");
            }

            ImGui::Separator();

            bool can_create = !is_empty && !invalid_chars && !exists;
            if (!can_create) ImGui::BeginDisabled();

            if (MinecraftButton("Create", ImVec2(120, 0), mc_primary())) {
                std::string seed_v = config_.selected_version.empty() ? "1.20.1" : config_.selected_version;
                Instance* ni = instance_manager_.create(new_name, seed_v, seed_v, config_.mod_loader);
                if (ni) {
                    ni->memory_mb = config_.memory_mb;
                    ni->nickname = nickname_buf_;
                    ni->save();

                    instance_manager_.set_selected(ni);
                    config_.selected_version = ni->mc_version;
                    config_.mod_loader = ni->mod_loader;
                    config_.memory_mb = ni->memory_mb;

                    for (int i = 0; i < RAM_OPTIONS_COUNT; ++i)
                        if (RAM_OPTIONS[i] == ni->memory_mb) { memory_index_ = i; break; }

                    save_settings();
                    ImGui::CloseCurrentPopup();
                }
            }
            if (!can_create) ImGui::EndDisabled();

            ImGui::SameLine();
            if (MinecraftButton("Cancel", ImVec2(120, 0), mc_secondary()))
                ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        bool can_delete = (cur_inst != nullptr) && (instance_manager_.all().size() > 1) && !is_working;
        if (!can_delete) ImGui::BeginDisabled();
        if (MinecraftButton("-", btn_size, mc_secondary())) ImGui::OpenPopup("Delete Instance");
        if (!can_delete) ImGui::EndDisabled();

        if (ImGui::BeginPopupModal("Delete Instance", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            if (cur_inst) {
                ImGui::Text("Are you sure you want to delete instance '%s'?", cur_inst->name.c_str());

                static bool permanent_delete = false;
                ImGui::Checkbox("Delete permanently (skip trash)", &permanent_delete);

                if (!permanent_delete) {
                    ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f),
                                       "Instance will be moved to ~/.creatorss/trash/");
                } else {
                    ImGui::TextColored(kError, "WARNING: All mods and saves will be permanently deleted!");
                }

                ImGui::Separator();
                if (MinecraftButton("Yes, Delete", ImVec2(120, 0), mc_active())) {
                    instance_manager_.remove(cur_inst->name, permanent_delete);
                    permanent_delete = false;

                    Instance* next_inst = instance_manager_.get_selected();
                    if (next_inst) {
                        config_.selected_version = next_inst->mc_version;
                        config_.mod_loader = next_inst->mod_loader;
                        config_.memory_mb = next_inst->memory_mb;
                        for (int i = 0; i < RAM_OPTIONS_COUNT; ++i)
                            if (RAM_OPTIONS[i] == next_inst->memory_mb) { memory_index_ = i; break; }
                    }
                    save_settings();
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (MinecraftButton("Cancel", ImVec2(120, 0), mc_secondary())) {
                    permanent_delete = false;
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::EndPopup();
        }

        // Quick version selector.
        ImGui::TextUnformatted(L.version.c_str());
        if (!release_versions_.empty()) {
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::BeginCombo("##version_combo", config_.selected_version.c_str())) {
                for (const auto& ver : release_versions_) {
                    bool is_selected = (ver == config_.selected_version);
                    if (ImGui::Selectable(ver.c_str(), is_selected)) {
                        config_.selected_version = ver;
                        if (version_supports_fabric(ver)) {
                            config_.mod_loader = preferred_mod_loader_;
                        } else {
                            config_.mod_loader = ModLoader::Vanilla;
                        }
                        save_settings();
                    }
                    if (is_selected) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
        } else {
            const ImVec2 r_sz(ImGui::CalcTextSize(L.reload.c_str()).x + 24.0f, 0.0f);
            if (MinecraftButton(L.reload.c_str(), r_sz, mc_primary())) reload_versions();
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, kError);
            ImGui::TextWrapped("%s", L.versions_failed.c_str());
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L.versions_failed_tip.c_str());
        }

        // Mod loader — full selector (the old glance line is gone).
        ImGui::TextUnformatted(L.mod_loader.c_str());
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);

        if (any_loader_ok) {
            if (ImGui::BeginCombo("##loader_combo", loader_str(config_.mod_loader))) {
                if (ImGui::Selectable("Vanilla", config_.mod_loader == ModLoader::Vanilla)) {
                    config_.mod_loader = ModLoader::Vanilla;
                    preferred_mod_loader_ = ModLoader::Vanilla;
                    save_settings();
                }
                if (config_.mod_loader == ModLoader::Vanilla) ImGui::SetItemDefaultFocus();
                if (fabric_ok) {
                    if (ImGui::Selectable("Fabric", config_.mod_loader == ModLoader::Fabric)) {
                        config_.mod_loader = ModLoader::Fabric;
                        preferred_mod_loader_ = ModLoader::Fabric;
                        save_settings();
                    }
                    if (config_.mod_loader == ModLoader::Fabric) ImGui::SetItemDefaultFocus();
                }
                if (forge_ok) {
                    if (ImGui::Selectable("Forge", config_.mod_loader == ModLoader::Forge)) {
                        config_.mod_loader = ModLoader::Forge;
                        save_settings();
                    }
                    if (config_.mod_loader == ModLoader::Forge) ImGui::SetItemDefaultFocus();
                }
                if (quilt_ok) {
                    if (ImGui::Selectable("Quilt", config_.mod_loader == ModLoader::Quilt)) {
                        config_.mod_loader = ModLoader::Quilt;
                        save_settings();
                    }
                    if (config_.mod_loader == ModLoader::Quilt) ImGui::SetItemDefaultFocus();
                }
                if (neoforge_ok) {
                    if (ImGui::Selectable("NeoForge", config_.mod_loader == ModLoader::NeoForge)) {
                        config_.mod_loader = ModLoader::NeoForge;
                        save_settings();
                    }
                    if (config_.mod_loader == ModLoader::NeoForge) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
        } else {
            ImGui::TextUnformatted("Vanilla");
        }
        ImGui::Dummy(ImVec2(0, 8));
        // ── Live RAM slider (default 3072 MB) ────────────────────────────────
        ImGui::TextUnformatted(L.memory_alloc.c_str());
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::SliderInt("##ram_slider", &config_.memory_mb, 512, 4096, "%d MB")) {
            int best = 0;
            for (int i = 0; i < RAM_OPTIONS_COUNT; ++i)
                if (std::abs(RAM_OPTIONS[i] - config_.memory_mb) <
                    std::abs(RAM_OPTIONS[best] - config_.memory_mb)) best = i;
            memory_index_ = best;
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) save_settings();
    }
    card_end(/*spacing=*/false);
    const float col_h = ImGui::GetCursorPos().y - p0.y;

    // Left column — matched to the right column so both cards end level.
    ImGui::SetCursorPos(p0);
    card_begin("##col_account", ImVec2(18, 14), ImVec2(half, col_h),
               /*auto_h=*/false);
    {
        ImGui::TextDisabled("%s", B.hero_account.c_str());
        ImGui::Separator();


        // Account switcher + inline Microsoft action.
        int cur_acc = config_.account_type == 1 ? 1 : 0;
        int msa_st = msa_state_.load();
        bool signed_in = false;
        std::string signed_name, ms_msg;
        {
            std::lock_guard<std::mutex> lk(msa_mutex_);
            signed_in = ms_signed_in_;
            signed_name = ms_session_.name;
            ms_msg = msa_message_;
        }
        std::string acc_label = cur_acc == 1 ? L.account_microsoft : L.account_offline;
        std::string act_label;
        if (cur_acc == 1)
            act_label = signed_in ? L.sign_out : (msa_st == 1 ? std::string("Cancel") : L.sign_in_ms);

        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##account_combo", acc_label.c_str())) {
            if (ImGui::Selectable(L.account_offline.c_str(), cur_acc == 0)) {
                config_.account_type = 0;
                save_settings();
            }
            if (cur_acc == 0) ImGui::SetItemDefaultFocus();
            if (ImGui::Selectable(L.account_microsoft.c_str(), cur_acc == 1)) {
                config_.account_type = 1;
                save_settings();
            }
            if (cur_acc == 1) ImGui::SetItemDefaultFocus();
            ImGui::EndCombo();
        }
        if (cur_acc == 1) {
            const ImVec2 act_sz(ImGui::CalcTextSize(act_label.c_str()).x + 24.0f, 0.0f);
            ImGui::SameLine();
            const McPalette& pal = signed_in ? mc_secondary() : mc_primary();
            if (MinecraftButton(act_label.c_str(), act_sz, pal)) {
                if (signed_in) sign_out_microsoft();
                else if (msa_st == 1) cancel_microsoft_sign_in();
                else start_microsoft_sign_in();
            }
            if (signed_in) {
                char buf[128];
                std::snprintf(buf, sizeof(buf), L.ms_signed_in_fmt.c_str(), signed_name.c_str());
                ImGui::TextColored(kAccentHi, "%s", buf);
            } else if (msa_st == 1) {
                if (!ms_msg.empty()) ImGui::TextWrapped("%s", ms_msg.c_str());
                ImGui::TextDisabled("%s", L.ms_waiting.c_str());
            } else if (msa_st == 3 && !ms_msg.empty()) {
                char buf[256];
                std::snprintf(buf, sizeof(buf), L.ms_error_fmt.c_str(), ms_msg.c_str());
                ImGui::TextColored(kError, "%s", buf);
            }
        }

        // Nickname (offline/local account).
        auto nick_filter = [](ImGuiInputTextCallbackData* data) -> int {
            ImWchar c = data->EventChar;
            if (c > 127) return 1;
            if (!nickname_char_ok(static_cast<unsigned char>(c))) return 1;
            return 0;
        };
        ImGui::TextUnformatted(L.nickname.c_str());
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputText("##nickname", nickname_buf_, sizeof(nickname_buf_),
                         ImGuiInputTextFlags_CallbackCharFilter, nick_filter, nullptr);
        if (ImGui::IsItemEdited()) {
            std::string clean = sanitize_nickname(nickname_buf_);
            if (clean != nickname_buf_) {
                std::snprintf(nickname_buf_, sizeof(nickname_buf_), "%s", clean.c_str());
                ++invalid_nick_drops_;
            }
        }
    }
    card_end(/*spacing=*/false);
    ImGui::SetCursorPos(ImVec2(p0.x, ImGui::GetCursorPos().y));
    ImGui::Dummy(ImVec2(0, 4));

    // ── Launch options: Ultra FPS pack + folder shortcuts ───────────────
    card_begin("##launch_opts");
    if (fabric_ok && config_.mod_loader == ModLoader::Fabric &&
        MinecraftInstaller::supportsPerformanceMods(config_.selected_version)) {
        if (ImGui::Checkbox(L.perf_mods.c_str(), &ultra_fps_checked_)) save_settings();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L.perf_mods_tip.c_str());
    }

    if (!is_working) {
        auto open_mods_dir = [&]() {
            std::string fabric_dir;
            if (config_.mod_loader == ModLoader::Fabric) {
                fabric_dir = MinecraftInstaller::findFabricDir(config_.selected_version);
                if (fabric_dir.empty()) {
                    LOG_WARN("[My Mods] Fabric is not installed for " << config_.selected_version);
                    set_status(sfmt(L.fabric_not_installed, config_.selected_version), 0.0f);
                    return;
                }
            }
            fs::path mods = instance_manager_.get_selected()
                                ? instance_manager_.get_selected()->mods_dir()
                                : launcher_paths::minecraft_dir() / "mods";
            std::error_code ec;
            fs::create_directories(mods, ec);
            JavaLauncher::open_url(u8s(mods));
        };
        auto open_resource_packs = [&]() {
            fs::path rp = instance_manager_.get_selected()
                              ? instance_manager_.get_selected()->resource_packs_dir()
                              : launcher_paths::minecraft_dir() / "resourcepacks";
            std::error_code ec;
            fs::create_directories(rp, ec);
            JavaLauncher::open_url(u8s(rp));
        };

        const bool has_mods_button = (config_.mod_loader == ModLoader::Fabric ||
                                      config_.mod_loader == ModLoader::Forge ||
                                      config_.mod_loader == ModLoader::Quilt ||
                                      config_.mod_loader == ModLoader::NeoForge);
        ImGui::Dummy(ImVec2(0, 4));
        if (has_mods_button) {
            const float half2 = row_item_width(2);
            if (MinecraftButton(L.my_mods.c_str(), ImVec2(half2, 0), mc_secondary())) {
                open_mods_dir();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L.my_mods_tip.c_str());
            ImGui::SameLine();
            if (MinecraftButton(L.resource_packs.c_str(), ImVec2(half2, 0), mc_secondary())) {
                open_resource_packs();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L.rp_tip.c_str());
        } else {
            if (MinecraftButton(L.resource_packs.c_str(), ImVec2(-FLT_MIN, 0), mc_secondary())) {
                open_resource_packs();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L.rp_tip.c_str());
        }
    }
    card_end();
    ImGui::Dummy(ImVec2(0, 4));

    // ── Bottom action bar: status + progress / PLAY — pinned to bottom ──
    std::string status_line;
    float pr = 0.0f;
    {
        std::lock_guard<std::mutex> lk(status_mutex_);
        status_line = status_text;
        pr = progress;
    }
    // Reserve the strip's natural height so it sits flush at the bottom of
    // the visible area (scrolls into view only on tiny windows).
    {
        const float line_h = ImGui::GetTextLineHeight();
        float inner;
        if (is_working)
            inner = line_h + 8.0f + 24.0f;               // status + progress
        else if (!status_line.empty())
            inner = line_h + 8.0f + 4.0f + 8.0f + 54.0f; // status + PLAY
        else
            inner = 4.0f + 8.0f + 54.0f;                 // PLAY only
        const float bar_h = inner + 28.0f;                // card padding 14x2
        const float avail = ImGui::GetContentRegionAvail().y;
        if (avail > bar_h + 4.0f)
            ImGui::Dummy(ImVec2(0, avail - bar_h));
    }
    card_begin("##action_bar");
    // ── Status + prominent PLAY button / live progress bar ───────────────
    if (is_working) {
        ImGui::TextUnformatted(status_line.c_str());
        if (download_checking()) {
            ImGui::SameLine();
            ImGui::Text("  %s", L.dl_checking.c_str());
        } else {
            double speed = download_speed_mbps();
            if (speed > 0.01) {
                ImGui::SameLine();
                char buf[64];
                std::snprintf(buf, sizeof(buf), L.dl_speed_fmt.c_str(), speed);
                ImGui::Text("  %s", buf);
            }
            int eta = download_eta_seconds();
            ImGui::SameLine();
            if (eta < 0) {
                ImGui::TextUnformatted("  \xE2\x80\x94");
            } else if (eta > 0) {
                int m = eta / 60;
                int s2 = eta % 60;
                char ebuf[64];
                std::snprintf(ebuf, sizeof(ebuf), L.dl_eta_fmt.c_str(), m, s2);
                ImGui::Text("  %s", ebuf);
            }
        }
        ImGui::ProgressBar(pr, ImVec2(-FLT_MIN, 24));
    } else {
        if (!status_line.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextUnformatted(status_line.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::Dummy(ImVec2(0, 4));
        // The big emerald PLAY — tactile bevel, hover tick, two-note chime.
        if (MinecraftButton(L.play.c_str(), ImVec2(-FLT_MIN, 54.0f), mc_primary(),
                            /*hover_tick=*/true, /*text_scale=*/1.35f)) {
            config_.nickname = nickname_buf_;
            save_settings();
            ui_sounds::play_launch();
            handle_play_button();
        }
    }
    card_end();
}

// ═══════════════════════════════════════════════════════════════════════
// INSTANCES — card grid with Select / Duplicate / Repair / Open Folder
// ═══════════════════════════════════════════════════════════════════════
void Launcher::draw_instances_page(const L10n& L, const L10nB& B) {
    using namespace ui_polish;
    panel_indent();
    page_title(B.tab_instances.c_str());
    (void)L;

    const auto& all = instance_manager_.all();
    if (all.empty()) {
        ImGui::TextDisabled("%s", B.inst_none.c_str());
        return;
    }

    Instance* sel = instance_manager_.get_selected();
    int idx = 0;
    for (const auto& up : all) {
        if (idx % 2 == 1) ImGui::SameLine();
        ImGui::BeginChild(("##inst_" + up->name).c_str(),
                          ImVec2(row_item_width(2), 0),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);

        ImGui::TextColored(ImVec4(0.87f, 0.88f, 0.93f, 1.0f), "%s", up->name.c_str());
        if (sel == up.get()) {
            ImGui::SameLine();
            ImGui::TextColored(kAccent, "%s", B.inst_active.c_str());
        }
        ImGui::TextDisabled("%s  •  %s  •  %d MB", up->mc_version.c_str(),
                            loader_str(up->mod_loader), up->memory_mb);
        ImGui::Dummy(ImVec2(0, 4));

        const float bw = row_item_width(2);
        const ImVec2 bsz(bw, 0.0f);

        const bool is_sel = (sel == up.get());
        if (is_sel) ImGui::BeginDisabled();
        if (MinecraftButton(B.inst_select.c_str(), bsz, mc_primary())) {
            instance_manager_.set_selected(up.get());
            config_.selected_version = up->mc_version;
            config_.mod_loader = up->mod_loader;
            config_.memory_mb = up->memory_mb;
            for (int i = 0; i < RAM_OPTIONS_COUNT; ++i)
                if (RAM_OPTIONS[i] == up->memory_mb) { memory_index_ = i; break; }
            save_settings();
        }
        if (is_sel) ImGui::EndDisabled();
        ImGui::SameLine();
        if (MinecraftButton(B.inst_duplicate.c_str(), bsz, mc_secondary())) {
            Instance* copy = instance_manager_.create(up->name + " (copy)", up->mc_version,
                                                      up->version_id, up->mod_loader);
            if (copy) {
                copy->memory_mb = up->memory_mb;
                copy->nickname = up->nickname;
                copy->java_path = up->java_path;
                copy->save();
                char msg[512];
                std::snprintf(msg, sizeof(msg), B.inst_dup_done.c_str(), copy->name.c_str());
                set_status(msg, -1.0f);
            }
        }

        ImGui::Dummy(ImVec2(0, 4));
        if (MinecraftButton(B.inst_repair.c_str(), bsz, mc_secondary()))
            repair_instance(up.get());
        ImGui::SameLine();
        if (MinecraftButton(B.inst_open.c_str(), bsz, mc_secondary())) {
            std::error_code ec;
            fs::create_directories(up->root_path, ec);
            JavaLauncher::open_url(u8s(up->root_path));
        }

        ImGui::EndChild();
        ++idx;
        if (idx % 2 == 0) ImGui::Dummy(ImVec2(0, 8));
    }
    if (idx % 2 == 1) ImGui::Dummy(ImVec2(0, 8));
}

// ── Version browser table rebuild ─────────────────────────────────────────
void Launcher::vb_rebuild() {
    vb_list_.clear();
    for (const auto& v : VersionManager::parse_manifest()) {
        int t;
        if (v.type == "release") t = 0;
        else if (v.type == "snapshot") t = 1;
        else if (v.type == "old_beta" || v.type == "old_alpha") t = 2;
        else continue;
        vb_list_.push_back({v.id, t});
    }
    vb_dirty_ = false;
    LOG_INFO("Version browser: " << vb_list_.size() << " entries");
}

// ═══════════════════════════════════════════════════════════════════════
// VERSIONS — instant search + filter pills + loader selector
// ═══════════════════════════════════════════════════════════════════════
void Launcher::draw_versions_page(const L10n& L, const L10nB& B) {
    using namespace ui_polish;
    panel_indent();
    page_title(L.tab_versions.c_str());
    if (vb_dirty_) vb_rebuild();

    // Search bar + reload (instant re-filter every keystroke).
    ImGui::SetNextItemWidth(std::max(140.0f, ImGui::GetContentRegionAvail().x - 110.0f));
    ImGui::InputTextWithHint("##vsearch", L.search_versions.c_str(),
                             vb_search_, sizeof(vb_search_));
    ImGui::SameLine();
    {
        const ImVec2 r_sz(ImGui::CalcTextSize(L.reload.c_str()).x + 24.0f, 0.0f);
        if (MinecraftButton(L.reload.c_str(), r_sz, mc_secondary())) reload_versions();
    }

    // Filter pills — chunky Ore bevel, crimson when active.
    const char* pills[5] = {L.filter_all.c_str(), L.filter_releases.c_str(),
                            L.filter_snapshots.c_str(), L.filter_old.c_str(),
                            L.filter_fabric.c_str()};
    for (int i = 0; i < 5; ++i) {
        if (i > 0) ImGui::SameLine();
        const bool act = (vb_filter_ == i);
        const float w = ImGui::CalcTextSize(pills[i]).x + 26.0f;
        const std::string lbl = std::string(pills[i]) + "##pill" + std::to_string(i);
        if (MinecraftButton(lbl.c_str(), ImVec2(w, 30),
                            act ? mc_active() : mc_secondary(), /*hover_tick=*/true))
            vb_filter_ = i;
    }
    ImGui::Dummy(ImVec2(0, 4));

    // ── Loader selector (Vanilla / Fabric / Forge / Quilt / NeoForge) ────
    ImGui::TextDisabled("%s", B.loader_label.c_str());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220.0f);
    if (ImGui::BeginCombo("##vl_loader", loader_str(config_.mod_loader))) {
        if (ImGui::Selectable("Vanilla", config_.mod_loader == ModLoader::Vanilla)) {
            config_.mod_loader = ModLoader::Vanilla;
            preferred_mod_loader_ = ModLoader::Vanilla;
            save_settings();
        }
        if (config_.mod_loader == ModLoader::Vanilla) ImGui::SetItemDefaultFocus();
        if (version_supports_fabric(config_.selected_version)) {
            if (ImGui::Selectable("Fabric", config_.mod_loader == ModLoader::Fabric)) {
                config_.mod_loader = ModLoader::Fabric;
                preferred_mod_loader_ = ModLoader::Fabric;
                save_settings();
            }
            if (config_.mod_loader == ModLoader::Fabric) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::Dummy(ImVec2(0, 4));

    // Filtered rows.
    std::string needle = vb_search_;
    std::transform(needle.begin(), needle.end(), needle.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::vector<int> rows;
    rows.reserve(vb_list_.size());
    for (int i = 0; i < static_cast<int>(vb_list_.size()); ++i) {
        const auto& e = vb_list_[i];
        if (vb_filter_ == 1 && e.type != 0) continue;
        if (vb_filter_ == 2 && e.type != 1) continue;
        if (vb_filter_ == 3 && e.type != 2) continue;
        if (vb_filter_ == 4 && !version_supports_fabric(e.id)) continue;
        if (!needle.empty()) {
            std::string idl = e.id;
            std::transform(idl.begin(), idl.end(), idl.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (idl.find(needle) == std::string::npos) continue;
        }
        rows.push_back(i);
    }

    ImGui::BeginChild("##vlist", ImVec2(0, 0), ImGuiChildFlags_Borders);
    if (rows.empty()) {
        ImGui::TextDisabled("%s", L.no_version_results.c_str());
        if (vb_list_.empty() && release_versions_.empty()) {
            ImGui::PushID("vb_empty");   // distinct from the toolbar Reload
            if (ImGui::Button(L.reload.c_str())) reload_versions();
            ImGui::PopID();
        }
    } else {
        ImGuiListClipper clip;
        clip.Begin(static_cast<int>(rows.size()));
        while (clip.Step()) {
            for (int r = clip.DisplayStart; r < clip.DisplayEnd; ++r) {
                const auto& e = vb_list_[rows[r]];
                const bool selected = (e.id == config_.selected_version);
                ImGui::PushID(rows[r]);
                if (ImGui::Selectable(e.id.c_str(), selected, 0, ImVec2(-FLT_MIN, 0))) {
                    config_.selected_version = e.id;
                    if (version_supports_fabric(e.id)) {
                        config_.mod_loader = preferred_mod_loader_;
                    } else {
                        config_.mod_loader = ModLoader::Vanilla;
                    }
                    save_settings();
                }
                if (e.type != 0) {
                    const char* badge = (e.type == 1) ? L.badge_snapshot.c_str()
                                                      : L.badge_old.c_str();
                    const ImVec2 ts = ImGui::CalcTextSize(badge);
                    const ImVec2 rmin = ImGui::GetItemRectMin();
                    const ImVec2 rmax = ImGui::GetItemRectMax();
                    ImGui::GetWindowDrawList()->AddText(
                        ImVec2(rmax.x - ts.x - 12.0f,
                               rmin.y + (rmax.y - rmin.y - ts.y) * 0.5f),
                        ImGui::GetColorU32(kMuted), badge);
                }
                ImGui::PopID();
            }
        }
    }
    ss_apply(ImGui::GetID("##vlist"));
    ImGui::EndChild();
}

// ── Installed mods / resource packs directory scan (lazy, file-backed) ───
void Launcher::refresh_pack_files() {
    pack_files_dirty_ = false;
    auto scan = [](const fs::path& dir, const char* ext, std::vector<PackFile>& out) {
        out.clear();
        std::error_code ec;
        const std::string dis_sfx = ".disabled";
        for (fs::directory_iterator it(dir, ec); !ec && it != fs::directory_iterator();
             it.increment(ec)) {
            std::error_code ec2;
            if (!it->is_regular_file(ec2)) continue;
            const std::string name = it->path().filename().string();
            std::string low = name;
            std::transform(low.begin(), low.end(), low.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            const bool disabled =
                low.size() > dis_sfx.size() &&
                low.compare(low.size() - dis_sfx.size(), dis_sfx.size(), dis_sfx) == 0;
            const std::string base = disabled ? low.substr(0, low.size() - dis_sfx.size()) : low;
            const std::string ext_s(ext);
            if (base.size() <= ext_s.size() ||
                base.compare(base.size() - ext_s.size(), ext_s.size(), ext_s) != 0)
                continue;
            PackFile pf;
            pf.filename = name;
            pf.title = name;
            if (disabled && pf.title.size() > dis_sfx.size())
                pf.title.erase(pf.title.size() - dis_sfx.size());
            pf.enabled = !disabled;
            out.push_back(std::move(pf));
        }
        std::sort(out.begin(), out.end(),
                  [](const PackFile& a, const PackFile& b) { return a.title < b.title; });
    };
    const auto sel = instance_manager_.get_selected();
    const fs::path mods = sel ? sel->mods_dir()
                              : launcher_paths::minecraft_dir() / "mods";
    const fs::path rp = sel ? sel->resource_packs_dir()
                            : launcher_paths::minecraft_dir() / "resourcepacks";
    scan(mods, ".jar", installed_mods_);
    scan(rp, ".zip", resource_packs_);
}

// ═══════════════════════════════════════════════════════════════════════
// FPS & MODS — Ultra FPS Boost pack + installed mods + resource packs
// ═══════════════════════════════════════════════════════════════════════
void Launcher::draw_fps_page(const L10n& L, const L10nB& B) {
    using namespace ui_polish;
    panel_indent();
    page_title(L.tab_fps.c_str());
    {
        // Rescan when the selected instance changes (create/select/delete).
        static std::string s_last_inst;
        const auto sel0 = instance_manager_.get_selected();
        const std::string cur0 = sel0 ? sel0->name : std::string();
        if (cur0 != s_last_inst) {
            s_last_inst = cur0;
            pack_files_dirty_ = true;
        }
    }
    if (pack_files_dirty_) refresh_pack_files();

    const bool fabric_ok = version_supports_fabric(config_.selected_version);
    const bool pack_ok = fabric_ok && config_.mod_loader == ModLoader::Fabric &&
                         MinecraftInstaller::supportsPerformanceMods(config_.selected_version);

    card_begin("##fps_pack");
    {
        ImGui::PushStyleColor(ImGuiCol_Text, kText);
        ImGui::TextUnformatted(B.fps_boost.c_str());
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L.perf_mods_tip.c_str());

        if (!pack_ok) ImGui::BeginDisabled();
        if (ImGui::Checkbox("##ultra_fps", &ultra_fps_checked_)) save_settings();
        if (!pack_ok) ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("%s", pack_ok ? "enabled for this version"
                                          : L.mods_need_fabric.c_str());

        ImGui::Dummy(ImVec2(0, 6));

        // The pack contents — what one click fetches from Modrinth.
        static const char* kPack[] = {
            "Fabric API", "Sodium", "Lithium", "FerriteCore",
            "ImmediatelyFast", "Entity Culling", "ModernFix",
            "BadOptimizations", "More Culling", "Noisium", "Dynamic FPS"};
        const ImGuiStyle& st2 = ImGui::GetStyle();
        const float col_w = (ImGui::GetContentRegionAvail().x - st2.ItemSpacing.x) * 0.5f;
        float col2_x = 0.0f;
        for (int i = 0; i < IM_ARRAYSIZE(kPack); ++i) {
            if (i % 2 == 0) {
                if (i > 0) ImGui::Dummy(ImVec2(0, 2));
                col2_x = ImGui::GetCursorPosX() + col_w;
            } else {
                ImGui::SetCursorPosX(col2_x);
            }
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float lh = ImGui::GetTextLineHeightWithSpacing();
            draw_check(ImVec2(p.x + 2.0f, p.y + lh * 0.25f), 11.0f,
                       ImGui::GetColorU32(kAccentHi));
            ImGui::Dummy(ImVec2(0, lh));
            ImGui::SameLine(0, 18);
            ImGui::TextUnformatted(kPack[i]);
        }

        ImGui::Dummy(ImVec2(0, 6));
        ImGui::Separator();
        ImGui::TextDisabled("%s", L.fps_pack_note.c_str());

        ImGui::Dummy(ImVec2(0, 4));
        ImGui::TextDisabled("%s: %s", L.extreme_potato.c_str(),
                            extreme_potato_ ? "ON" : "OFF");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L.extreme_tip.c_str());

        if (!is_working) {
            ImGui::Dummy(ImVec2(0, 6));
            const float half = row_item_width(2);
            if (MinecraftButton(L.my_mods.c_str(), ImVec2(half, 0), mc_secondary())) {
                fs::path mods = instance_manager_.get_selected()
                                    ? instance_manager_.get_selected()->mods_dir()
                                    : launcher_paths::minecraft_dir() / "mods";
                std::error_code ec;
                fs::create_directories(mods, ec);
                JavaLauncher::open_url(u8s(mods));
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L.my_mods_tip.c_str());
            ImGui::SameLine();
            if (MinecraftButton(L.resource_packs.c_str(), ImVec2(half, 0), mc_secondary())) {
                fs::path rp = instance_manager_.get_selected()
                                  ? instance_manager_.get_selected()->resource_packs_dir()
                                  : launcher_paths::minecraft_dir() / "resourcepacks";
                std::error_code ec;
                fs::create_directories(rp, ec);
                JavaLauncher::open_url(u8s(rp));
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L.rp_tip.c_str());
        }
    }
    card_end();

    ImGui::Dummy(ImVec2(0, 10));

    // ── Installed mods (enable/disable = rename .jar ↔ .jar.disabled) ───
    card_begin("##installed_mods");
    ImGui::TextUnformatted(B.mods_title.c_str());
    ImGui::SameLine();
    {
        const ImVec2 rs(ImGui::CalcTextSize(L.reload.c_str()).x + 24.0f, 0.0f);
        if (MinecraftButton(L.reload.c_str(), rs, mc_secondary()))
            pack_files_dirty_ = true;
    }
    ImGui::Dummy(ImVec2(0, 4));
    if (installed_mods_.empty()) {
        ImGui::TextDisabled("%s", B.mods_none.c_str());
    } else {
        const auto sel = instance_manager_.get_selected();
        const fs::path mods = sel ? sel->mods_dir()
                                  : launcher_paths::minecraft_dir() / "mods";
        for (size_t i = 0; i < installed_mods_.size(); ++i) {
            PackFile& f = installed_mods_[i];
            ImGui::PushID((int)i);
            bool en = f.enabled;
            if (ImGui::Checkbox(f.title.c_str(), &en)) {
                std::error_code ec;
                fs::path from = mods / f.filename;
                fs::path to = en ? mods / f.title : mods / (f.filename + ".disabled");
                fs::rename(from, to, ec);
                if (ec) {
                    LOG_ERROR("mod toggle failed: " << ec.message());
                } else {
                    f.filename = to.filename().string();
                    f.enabled = en;
                    LOG_INFO(std::string("mod ") + (en ? "enabled: " : "disabled: ") + f.title);
                }
            }
            if (!f.enabled && ImGui::IsItemHovered())
                ImGui::SetTooltip("Disabled — rename back to .jar to enable");
            ImGui::PopID();
        }
    }
    card_end();

    ImGui::Dummy(ImVec2(0, 10));

    // ── Resource packs ───────────────────────────────────────────────────
    card_begin("##res_packs");
    ImGui::TextUnformatted(B.rp_title.c_str());
    ImGui::Dummy(ImVec2(0, 4));
    if (resource_packs_.empty()) {
        ImGui::TextDisabled("%s", B.rp_none.c_str());
    } else {
        const auto sel = instance_manager_.get_selected();
        const fs::path rp = sel ? sel->resource_packs_dir()
                                : launcher_paths::minecraft_dir() / "resourcepacks";
        for (size_t i = 0; i < resource_packs_.size(); ++i) {
            PackFile& f = resource_packs_[i];
            ImGui::PushID((int)i);
            bool en = f.enabled;
            if (ImGui::Checkbox(f.title.c_str(), &en)) {
                std::error_code ec;
                fs::path from = rp / f.filename;
                fs::path to = en ? rp / f.title : rp / (f.filename + ".disabled");
                fs::rename(from, to, ec);
                if (ec) {
                    LOG_ERROR("resource pack toggle failed: " << ec.message());
                } else {
                    f.filename = to.filename().string();
                    f.enabled = en;
                }
            }
            ImGui::PopID();
        }
    }
    card_end();
}

// ═══════════════════════════════════════════════════════════════════════
// WARDROBE — offline skin preview + custom .png selector (stb_image)
// ═══════════════════════════════════════════════════════════════════════
namespace {
int g_skin_w = 64, g_skin_h = 64;   // active skin layout (for UVs)

// Deterministic 64x64 classic Steve-style skin (no external files).
std::vector<unsigned char> procedural_steve(int& w, int& h) {
    w = h = 64;
    std::vector<unsigned char> px(64 * 64 * 4, 0);
    auto put = [&](int x, int y, int r, int g, int b, int a = 255) {
        if (x < 0 || x >= 64 || y < 0 || y >= 64) return;
        const size_t o = ((size_t)y * 64 + x) * 4;
        px[o] = (unsigned char)r; px[o + 1] = (unsigned char)g;
        px[o + 2] = (unsigned char)b; px[o + 3] = (unsigned char)a;
    };
    const auto fill = [&](int x0, int y0, int fw, int fh, int r, int g, int b) {
        for (int y = y0; y < y0 + fh; ++y)
            for (int x = x0; x < x0 + fw; ++x) put(x, y, r, g, b);
    };
    const unsigned char skin[3] = {0xB8, 0x82, 0x5C};   // #B8825C
    const unsigned char shirt[3] = {0x00, 0xA3, 0xA3};  // #00A3A3
    const unsigned char pants[3] = {0x3B, 0x44, 0x94};  // #3B4494

    // head
    fill(8, 8, 8, 8, skin[0], skin[1], skin[2]);
    fill(24, 8, 8, 8, skin[0], skin[1], skin[2]);
    fill(8, 0, 8, 8, 0x3F, 0x2A, 0x1E);    // hair top
    fill(0, 8, 8, 8, 0x3F, 0x2A, 0x1E);    // hair left
    fill(16, 8, 8, 8, 0x3F, 0x2A, 0x1E);   // hair right
    fill(8, 16, 8, 8, skin[0], skin[1], skin[2]);   // chin
    fill(24, 16, 8, 8, skin[0], skin[1], skin[2]);
    fill(11, 12, 2, 2, 255, 255, 255);     // eyes
    fill(13, 12, 2, 2, 0x3F, 0x5A, 0x9E);
    fill(11, 13, 2, 2, 255, 255, 255);
    fill(13, 13, 2, 2, 0x3F, 0x5A, 0x9E);

    // body (front/back/sides/top/bottom)
    fill(20, 20, 8, 12, shirt[0], shirt[1], shirt[2]);
    fill(32, 20, 8, 12, shirt[0], shirt[1], shirt[2]);
    fill(16, 20, 4, 12, (int)shirt[0] * 8 / 10, (int)shirt[1] * 8 / 10, (int)shirt[2] * 8 / 10);
    fill(28, 20, 4, 12, (int)shirt[0] * 8 / 10, (int)shirt[1] * 8 / 10, (int)shirt[2] * 8 / 10);
    fill(20, 16, 8, 4, shirt[0], shirt[1], shirt[2]);
    fill(24, 16, 8, 4, shirt[0], shirt[1], shirt[2]);

    // arms (skin)
    fill(44, 20, 4, 12, skin[0], skin[1], skin[2]);
    fill(52, 20, 4, 12, skin[0], skin[1], skin[2]);
    fill(40, 20, 4, 12, skin[0] * 8 / 10, skin[1] * 8 / 10, skin[2] * 8 / 10);
    fill(48, 20, 4, 12, skin[0] * 8 / 10, skin[1] * 8 / 10, skin[2] * 8 / 10);
    fill(44, 16, 4, 4, skin[0], skin[1], skin[2]);
    fill(48, 16, 4, 4, skin[0], skin[1], skin[2]);

    // legs (pants)
    fill(4, 20, 4, 12, pants[0], pants[1], pants[2]);
    fill(12, 20, 4, 12, pants[0], pants[1], pants[2]);
    fill(0, 20, 4, 12, pants[0] * 8 / 10, pants[1] * 8 / 10, pants[2] * 8 / 10);
    fill(8, 20, 4, 12, pants[0] * 8 / 10, pants[1] * 8 / 10, pants[2] * 8 / 10);
    fill(4, 16, 4, 4, pants[0], pants[1], pants[2]);
    fill(8, 16, 4, 4, pants[0], pants[1], pants[2]);
    return px;
}
} // namespace

void Launcher::ensure_skin_texture() {
    if (!skin_tex_dirty_) return;
    skin_tex_dirty_ = false;
    if (skin_tex_) {
        glDeleteTextures(1, &skin_tex_);
        skin_tex_ = 0;
    }
    int w = 0, h = 0;
    std::vector<unsigned char> rgba;
    std::error_code ec;
    const fs::path file = launcher_paths::launcher_dir() / "skin.png";
    if (skin_custom_ && fs::exists(file, ec)) {
        unsigned char* data = stbi_load(u8s(file).c_str(), &w, &h, nullptr, 4);
        if (data) {
            if (w == 64 && (h == 64 || h == 32))
                rgba.assign(data, data + (size_t)w * h * 4);
            else
                set_status(tr2().skin_bad.c_str(), -1.0f);
            stbi_image_free(data);
        }
    }
    if (rgba.empty()) {
        rgba = procedural_steve(w, h);
    }
    g_skin_w = w;
    g_skin_h = h;
    glGenTextures(1, &skin_tex_);
    glBindTexture(GL_TEXTURE_2D, skin_tex_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    glBindTexture(GL_TEXTURE_2D, 0);
}

void Launcher::load_skin_from(const std::string& path, bool custom) {
    std::error_code ec;
    if (!custom) {
        fs::remove(launcher_paths::launcher_dir() / "skin.png", ec);
        skin_custom_ = false;
        skin_tex_dirty_ = true;
        return;
    }
    int w = 0, h = 0;
    unsigned char* data = stbi_load(path.c_str(), &w, &h, nullptr, 4);
    if (!data || w != 64 || (h != 64 && h != 32)) {
        if (data) stbi_image_free(data);
        set_status(tr2().skin_bad.c_str(), -1.0f);
        return;
    }
    stbi_image_free(data);
    fs::copy_file(path, launcher_paths::launcher_dir() / "skin.png",
                  fs::copy_options::overwrite_existing, ec);
    if (ec) {
        set_status("Failed to copy skin: " + ec.message(), -1.0f);
        return;
    }
    skin_custom_ = true;
    skin_tex_dirty_ = true;
    char msg[512];
    std::snprintf(msg, sizeof(msg), tr2().skin_loaded.c_str(),
                  fs::path(path).filename().string().c_str());
    set_status(msg, -1.0f);
}

void Launcher::draw_wardrobe_page(const L10n& L, const L10nB& B) {
    using namespace ui_polish;
    panel_indent();
    page_title(B.skin_title.c_str());
    (void)L;
    ensure_skin_texture();

    // ── Preview card (flat paper-doll, pixel-snapped) ────────────────────
    card_begin("##skin_preview");
    if (skin_tex_) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const float avail_w = ImGui::GetContentRegionAvail().x;
        const float cx = std::floor(p0.x + avail_w * 0.5f);
        const float top = std::floor(p0.y);
        const float s = 6.0f;   // 8px skin unit → 48px
        const float W = (float)g_skin_w, H = (float)g_skin_h;
        const bool legacy = (g_skin_h == 32);

        struct Part { float u, v, pw, ph, dx, dy; };
        const Part parts[] = {
            { 8,  8, 8, 8,  -4.0f, 0.0f},   // head
            {20, 20, 8, 12, -4.0f, 8.0f},   // body
            {44, 20, 4, 12,  4.0f, 8.0f},   // right arm
            {legacy ? 44.0f : 36.0f, legacy ? 20.0f : 52.0f, 4, 12, -8.0f, 8.0f},  // left arm
            { 4, 20, 4, 12,  0.0f, 20.0f},  // right leg
            {legacy ? 4.0f : 20.0f, legacy ? 20.0f : 52.0f, 4, 12, -4.0f, 20.0f}, // left leg
        };
        for (const Part& pt : parts) {
            const ImVec2 a(cx + pt.dx * s, top + pt.dy * s);
            const ImVec2 b(a.x + pt.pw * s, a.y + pt.ph * s);
            dl->AddImage(ImTextureID(skin_tex_), a, b,
                         ImVec2(pt.u / W, pt.v / H),
                         ImVec2((pt.u + pt.pw) / W, (pt.v + pt.ph) / H));
            dl->AddRect(a, b, IM_COL32(14, 15, 18, 255));
        }
        // hat overlay for depth (head layer).
        const ImVec2 ha(cx - 4.0f * s, top);
        dl->AddImage(ImTextureID(skin_tex_), ha, ImVec2(ha.x + 8 * s, ha.y + 8 * s),
                     ImVec2(40.0f / W, 8.0f / H), ImVec2(48.0f / W, 16.0f / H));
        ImGui::Dummy(ImVec2(0, 32.0f * s));
    } else {
        ImGui::TextDisabled("Building skin preview...");
        ImGui::Dummy(ImVec2(0, 160));
    }
    ImGui::Dummy(ImVec2(0, 6));
    ImGui::TextDisabled("%s", B.skin_hint.c_str());
    card_end();

    ImGui::Dummy(ImVec2(0, 10));

    // ── Selector card ────────────────────────────────────────────────────
    card_begin("##skin_select");
    static char skin_path_buf_[1024] = "";
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##skin_path", "C:\\path\\to\\skin.png  (or  ~/skin.png)",
                             skin_path_buf_, sizeof(skin_path_buf_));
    ImGui::Dummy(ImVec2(0, 4));
    {
        const ImVec2 load_sz(ImGui::CalcTextSize(B.skin_load.c_str()).x + 24.0f, 0.0f);
        if (MinecraftButton(B.skin_load.c_str(), load_sz, mc_primary()))
            if (skin_path_buf_[0]) load_skin_from(skin_path_buf_, true);
        ImGui::SameLine(0, 8);
        const ImVec2 reset_sz(ImGui::CalcTextSize(B.skin_reset.c_str()).x + 24.0f, 0.0f);
        if (MinecraftButton(B.skin_reset.c_str(), reset_sz, mc_secondary()))
            load_skin_from("", false);
        ImGui::SameLine(0, 8);
        const ImVec2 folder_sz(ImGui::CalcTextSize(B.skin_open.c_str()).x + 24.0f, 0.0f);
        if (MinecraftButton(B.skin_open.c_str(), folder_sz, mc_secondary())) {
            std::error_code ec;
            fs::create_directories(launcher_paths::launcher_dir(), ec);
            JavaLauncher::open_url(u8s(launcher_paths::launcher_dir()));
        }
    }
    std::string status_line;
    {
        std::lock_guard<std::mutex> lk(status_mutex_);
        status_line = status_text;
    }
    if (!status_line.empty() &&
        (status_line.find("Skin") != std::string::npos ||
         status_line.find("skin") != std::string::npos ||
         status_line.find("Invalid") != std::string::npos)) {
        ImGui::Dummy(ImVec2(0, 4));
        ImGui::TextDisabled("%s", status_line.c_str());
    }
    card_end();
}

// ═══════════════════════════════════════════════════════════════════════
// CONSOLE — live color-coded log + Copy Log + Clear
// ═══════════════════════════════════════════════════════════════════════
void Launcher::console_read_from(int src) {
    static int s_last_src = -1;
    if (s_last_src != src) {
        s_last_src = src;
        console_mark_[src] = 0;   // source switch → full tail of the new log
    }
    console_last_read_ = ImGui::GetTime();
    console_lines_.clear();
    const fs::path p = (src == 0)
        ? fs::path(logger::log_file_path())
        : launcher_paths::launcher_dir() / "game.log";
    std::ifstream in(p, std::ios::binary);
    if (!in) { console_mark_[src] = 0; return; }
    in.seekg(0, std::ios::end);
    const std::streamoff sz = in.tellg();

    auto push_lines = [this](std::string data, bool drop_head) {
        std::istringstream ss(data);
        std::string line;
        bool first = true;
        while (std::getline(ss, line)) {
            if (first && drop_head) { first = false; continue; }
            first = false;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty()) console_lines_.push_back(std::move(line));
        }
        constexpr size_t kMaxLines = 4000;
        if (console_lines_.size() > kMaxLines)
            console_lines_.erase(console_lines_.begin(),
                                 console_lines_.begin() +
                                 static_cast<std::ptrdiff_t>(console_lines_.size() - kMaxLines));
    };

    const std::streamoff mark = console_mark_[src];
    if (mark > 0 && mark <= sz) {
        if (mark == sz) return;   // nothing new (Clear() view stays clear)
        // Incremental append from the last byte we showed. Only drop the
        // first fragment when the mark landed mid-line.
        bool drop_head = false;
        if (mark > 0) {
            in.clear();
            in.seekg(mark - 1);
            char prev = 0;
            if (in.get(prev)) drop_head = (prev != '\n');
        }
        in.clear();
        in.seekg(mark);
        std::string data((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
        push_lines(std::move(data), drop_head);
        console_mark_[src] = sz;
        return;
    }
    // Full tail read (first open / file shrank / mark reset).
    const std::streamoff take = std::min<std::streamoff>(sz, 128 * 1024);
    if (take <= 0) { console_mark_[src] = sz; return; }
    in.clear();
    in.seekg(sz - take);
    std::string data((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
    in.close();
    push_lines(std::move(data), take < sz);   // drop partial head line
    console_mark_[src] = sz;
}

void Launcher::console_read() { console_read_from(console_src_); }

void Launcher::draw_console_page(const L10n& L, const L10nB& B) {
    using namespace ui_polish;
    panel_indent();
    page_title(L.tab_console.c_str());

    // ── Toolbar: source, reload, copy, clear, autoscroll ─────────────────
    const char* srcs[2] = {L.console_src_launcher.c_str(), L.console_src_game.c_str()};
    ImGui::SetNextItemWidth(240);
    if (ImGui::Combo("##console_src", &console_src_, srcs, 2))
        console_last_read_ = -1.0;
    ImGui::SameLine();
    {
        const ImVec2 rs(ImGui::CalcTextSize(L.console_reload.c_str()).x + 24.0f, 0.0f);
        if (MinecraftButton(L.console_reload.c_str(), rs, mc_secondary()))
            console_last_read_ = -1.0;
        ImGui::SameLine(0, 8);
        const ImVec2 cs(ImGui::CalcTextSize(B.copy_log.c_str()).x + 24.0f, 0.0f);
        if (MinecraftButton(B.copy_log.c_str(), cs, mc_secondary())) {
            std::string joined;
            for (const auto& l : console_lines_) { joined += l; joined += '\n'; }
            ImGui::SetClipboardText(joined.c_str());
            set_status(B.log_copied, -1.0f);
        }
        ImGui::SameLine(0, 8);
        const ImVec2 xs(ImGui::CalcTextSize(B.clear_log.c_str()).x + 24.0f, 0.0f);
        if (MinecraftButton(B.clear_log.c_str(), xs, mc_secondary())) {
            const fs::path p = (console_src_ == 0)
                ? fs::path(logger::log_file_path())
                : launcher_paths::launcher_dir() / "game.log";
            std::error_code ec;
            const auto sz = fs::file_size(p, ec);
            console_mark_[console_src_] = ec ? 0 : (std::streamoff)sz;
            console_lines_.clear();
            console_last_read_ = ImGui::GetTime();
        }
    }
    ImGui::SameLine();
    ImGui::Checkbox(L.console_autoscroll.c_str(), &console_autoscroll_);
    ImGui::Dummy(ImVec2(0, 4));

    const double now = ImGui::GetTime();
    if (console_last_read_ < 0.0 || now - console_last_read_ > 0.4)
        console_read();

    // ── Log view (color-coded: errors red, warnings amber, debug grey) ───
    ImGui::BeginChild("##console_out", ImVec2(0, 0), ImGuiChildFlags_Borders);
    if (console_lines_.empty()) {
        ImGui::TextDisabled("%s", L.console_empty.c_str());
    } else {
        ImGuiListClipper clip;
        clip.Begin(static_cast<int>(console_lines_.size()));
        while (clip.Step()) {
            for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
                const std::string& line = console_lines_[i];
                ImGui::PushStyleColor(ImGuiCol_Text, console_line_color(line));
                ImGui::TextUnformatted(line.c_str());
                ImGui::PopStyleColor();
            }
        }
        if (console_autoscroll_) {
            g_ss.target = ImGui::GetScrollMaxY();
            g_ss.has = true;
        }
    }
    ss_apply(ImGui::GetID("##console_out"));
    ImGui::EndChild();
}

// ── Repair: delete .complete markers so the pack verifies + reinstalls ───
void Launcher::repair_instance(Instance* inst) {
    if (!inst || is_working) return;
    if (aux_thread_.joinable()) aux_thread_.join();
    is_working = true;
    set_status(sfmt(tr2().inst_repairing, inst->name), 0.1f);
    aux_thread_ = std::thread([this, inst] {
        const std::string vid = inst->mc_version;
        std::error_code ec;
        if (!vid.empty()) {
            fs::remove(launcher_paths::shared_versions_dir() / vid / ".complete", ec);
            fs::remove(launcher_paths::shared_versions_dir() / inst->mc_version / ".complete", ec);
        }
        set_status("Verifying files...", 0.4f);
        try {
            MinecraftInstaller::install(vid);
            if (inst->mod_loader == ModLoader::Fabric &&
                MinecraftInstaller::supportsPerformanceMods(vid)) {
                set_status("Installing Fabric loader...", 0.8f);
                MinecraftInstaller::installFabric(vid);
            }
            set_status(sfmt(tr2().inst_repair_done, inst->name), -1.0f);
        } catch (const std::exception& e) {
            set_status(std::string("Repair failed: ") + e.what(), -1.0f);
        }
        is_working = false;
    });
}

// ── Minimize while the game runs; restore when it closes ─────────────────
void Launcher::start_game_watcher() {
    // Self-contained thread: never blocks the caller (it may still be
    // waiting on a previous game's exit).
    if (watcher_.joinable()) watcher_.detach();
    watcher_ = std::thread([pid_file = u8s(launcher_paths::launcher_dir() / "last_game.pid")] {
        // Wait for the game process to actually start.
        long long pid = 0;
        for (int i = 0; i < 400 && pid <= 0; ++i) {
            std::ifstream pf(pid_file);
            if (pf) pf >> pid;
            if (pid <= 0) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (pid <= 0) { g_game_exited = true; return; }
#ifdef _WIN32
        HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
        if (h) {
            WaitForSingleObject(h, INFINITE);
            CloseHandle(h);
        }
#else
        for (int i = 0; i < 36000; ++i) {   // ~2.5 h at 250 ms
            pid_t r = waitpid((pid_t)pid, nullptr, WNOHANG);
            if (r == (pid_t)pid || r < 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
#endif
        std::error_code ec;
        fs::remove(pid_file, ec);
        g_game_exited = true;
    });
}

// ═══════════════════════════════════════════════════════════════════════
// SETTINGS — language, account, potato, Java path, JVM flags, UI sounds
// ═══════════════════════════════════════════════════════════════════════
void Launcher::draw_settings_page(const L10n& L, const L10nB& B) {
    using namespace ui_polish;
    panel_indent();
    page_title(L.settings.c_str());

    card_begin("##settings_card");

    // Language.
    ImGui::TextUnformatted(L.language.c_str());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    const char* langs[] = {"English", "\xD0\xA0\xD1\x83\xD1\x81\xD1\x81\xD0\xBA\xD0\xB8\xD0\xB9"};
    int cur_lang = static_cast<int>(lang_.load());
    if (ImGui::Combo("##lang", &cur_lang, langs, IM_ARRAYSIZE(langs))) {
        lang_ = static_cast<UiLang>(cur_lang);
        save_settings();
        set_status(tr().ready, 0.0f);
    }

    ImGui::Dummy(ImVec2(0, 4));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, 4));

    // Account: offline/local by default, Microsoft optional (full flow).
    ImGui::TextUnformatted(L.account.c_str());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    {
        int cur_acc = config_.account_type == 1 ? 1 : 0;
        if (ImGui::BeginCombo("##account_combo",
                              cur_acc == 1 ? L.account_microsoft.c_str()
                                           : L.account_offline.c_str())) {
            if (ImGui::Selectable(L.account_offline.c_str(), cur_acc == 0)) {
                config_.account_type = 0;
                save_settings();
            }
            if (cur_acc == 0) ImGui::SetItemDefaultFocus();
            if (ImGui::Selectable(L.account_microsoft.c_str(), cur_acc == 1)) {
                config_.account_type = 1;
                save_settings();
            }
            if (cur_acc == 1) ImGui::SetItemDefaultFocus();
            ImGui::EndCombo();
        }
    }
    if (config_.account_type == 1) {
        int stt = msa_state_.load();
        bool signed_in = false;
        std::string signed_name, msg;
        {
            std::lock_guard<std::mutex> lk(msa_mutex_);
            signed_in = ms_signed_in_;
            signed_name = ms_session_.name;
            msg = msa_message_;
        }
        if (signed_in) {
            char buf[128];
            std::snprintf(buf, sizeof(buf), L.ms_signed_in_fmt.c_str(), signed_name.c_str());
            ImGui::TextWrapped("%s", buf);
            ImGui::SameLine();
            if (MinecraftButton(L.sign_out.c_str(),
                                ImVec2(ImGui::CalcTextSize(L.sign_out.c_str()).x + 24.0f, 0.0f),
                                mc_secondary()))
                sign_out_microsoft();
        } else if (stt == 1) {
            if (!msg.empty()) ImGui::TextWrapped("%s", msg.c_str());
            ImGui::TextDisabled("%s", L.ms_waiting.c_str());
            ImGui::SameLine();
            if (MinecraftButton("Cancel",
                                ImVec2(ImGui::CalcTextSize("Cancel").x + 24.0f, 0.0f),
                                mc_secondary()))
                cancel_microsoft_sign_in();
        } else {
            if (stt == 3 && !msg.empty()) {
                char buf[256];
                std::snprintf(buf, sizeof(buf), L.ms_error_fmt.c_str(), msg.c_str());
                ImGui::TextColored(kError, "%s", buf);
            }
            if (MinecraftButton(L.sign_in_ms.c_str(),
                                ImVec2(-FLT_MIN, 0), mc_primary()))
                start_microsoft_sign_in();
        }
    }

    ImGui::Dummy(ImVec2(0, 4));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, 4));

    // ── Borderless fullscreen (also F11 + top-right header button) ──────
    {
        const std::string fs_lab =
            fullscreen_ ? B.fullscreen_off : B.fullscreen_on;
        if (MinecraftButton(fs_lab.c_str(), ImVec2(-FLT_MIN, 0),
                            fullscreen_ ? mc_active() : mc_secondary(),
                            /*hover_tick=*/true))
            toggle_fullscreen();
    }

    ImGui::Dummy(ImVec2(0, 4));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, 4));

    // Extreme Potato / Max FPS preset (aggressive options.txt + GC threads).
    if (ImGui::Checkbox(L.extreme_potato.c_str(), &extreme_potato_)) save_settings();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L.extreme_tip.c_str());
    ImGui::TextDisabled("%s", L.fps_pack_note.c_str());

    ImGui::Dummy(ImVec2(0, 4));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, 4));

    // ── Java path (auto-detect default) ──────────────────────────────────
    ImGui::TextUnformatted(B.java_path.c_str());
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##java_path", B.java_path_hint.c_str(),
                             java_path_buf_, sizeof(java_path_buf_));
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        config_.java_path = java_path_buf_;
        save_settings();
    }
    ImGui::SameLine();
    if (MinecraftButton(B.java_reset.c_str(),
                        ImVec2(ImGui::CalcTextSize(B.java_reset.c_str()).x + 24.0f, 0.0f),
                        mc_secondary())) {
        config_.java_path.clear();
        java_path_buf_[0] = '\0';
        save_settings();
    }

    ImGui::Dummy(ImVec2(0, 8));
    ImGui::TextUnformatted(B.jvm_flags.c_str());
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextMultiline("##jvm_flags", jvm_flags_buf_, sizeof(jvm_flags_buf_),
                              ImVec2(-FLT_MIN, 76.0f));
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        jvm_flags_ = jvm_flags_buf_;
        config_.jvm_flags = jvm_flags_;
        save_settings();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", B.jvm_flags_hint.c_str());

    ImGui::Dummy(ImVec2(0, 4));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, 4));

    // ── UI Sounds + exit-on-launch ───────────────────────────────────────
    ImGui::Checkbox(B.ui_sounds.c_str(), &ui_sounds_on_);
    if (ImGui::IsItemEdited()) {
        ui_sounds::set_enabled(ui_sounds_on_);
        save_settings();
    }
    ImGui::TextUnformatted(B.ui_volume.c_str());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(260.0f);
    {
        float vol_pct = ui_volume_ * 100.0f;
        if (ImGui::SliderFloat("##ui_vol", &vol_pct, 0.0f, 100.0f, "%.0f%%")) {
            ui_volume_ = vol_pct / 100.0f;
            ui_sounds::set_volume(ui_volume_);
        }
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) save_settings();

    ImGui::Dummy(ImVec2(0, 8));
    ImGui::Checkbox(B.exit_on_launch.c_str(), &exit_on_launch_);
    if (ImGui::IsItemEdited()) {
        config_.exit_on_launch = exit_on_launch_;
        save_settings();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", B.exit_on_launch_hint.c_str());

    card_end();
}

// ═══════════════════════════════════════════════════════════════════════
// CUSTOMIZE & ACCESSIBILITY — live wallpaper, accent theme, fonts, a11y
// ═══════════════════════════════════════════════════════════════════════
void Launcher::draw_customize_page(const L10n& /*L*/, const L10nB& B) {
    using namespace ui_polish;
    panel_indent();
    page_title(B.tab_customize.c_str());

    // ── Background: live .mp4 wallpaper + frosted tint ───────────────────
    card_begin("##bg_card");
    ImGui::TextColored(kText, "%s", B.bg_title.c_str());
    ImGui::Separator();

    if (ImGui::Checkbox(B.bg_live.c_str(), &wallpaper_on_)) {
        wallpaper::set_enabled(wallpaper_on_);
        save_settings();
    }

    // Wallpaper picker: built-in meadow + every .mp4 in backgrounds/.
    bg_files_dirty_ = true;   // live rescan while this tab is open
    if (bg_files_dirty_) {
        bg_files_ = wallpaper::list();
        bg_files_dirty_ = false;
    }
    std::vector<std::string> items;
    items.reserve(bg_files_.size() + 1);
    items.push_back(std::string());          // index 0 → procedural meadow
    items.insert(items.end(), bg_files_.begin(), bg_files_.end());
    std::vector<const char*> item_ptrs;
    item_ptrs.reserve(items.size());
    item_ptrs.push_back(B.bg_proc.c_str());  // label for the empty entry
    for (size_t i = 1; i < items.size(); ++i) item_ptrs.push_back(items[i].c_str());
    int cur = 0;
    for (int i = 0; i < (int)bg_files_.size(); ++i)
        if (wallpaper_file_ == bg_files_[i]) cur = i + 1;
    ImGui::TextUnformatted(B.bg_pick.c_str());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::Combo("##wallpaper", &cur, item_ptrs.data(), (int)item_ptrs.size())) {
        wallpaper_file_ = (cur == 0) ? std::string() : bg_files_[cur - 1];
        wallpaper::set_source(wallpaper_file_);
        save_settings();
    }
    // ── Explicit wallpaper status ────────────────────────────────────────
    if (!wallpaper_file_.empty())
        ImGui::TextColored(ImVec4(0.4235f, 0.7647f, 0.2863f, 1.0f),
                           "Active Wallpaper: %s", wallpaper_file_.c_str());
    else
        ImGui::TextDisabled("No .mp4 loaded — click Import .mp4 Wallpaper");
    if (bg_files_.empty())
        ImGui::TextDisabled("%s", B.bg_none.c_str());

    // Import .mp4 → copied into backgrounds/ (Windows file dialog).
#ifndef _WIN32
    ImGui::BeginDisabled();
#endif
    if (MinecraftButton(B.bg_import.c_str(), ImVec2(row_item_width(2), 0),
                        mc_secondary(), /*hover_tick=*/true)) {
#ifdef _WIN32
        const auto picked = wallpaper::pick_mp4_dialog();
        if (!picked.empty()) {
            const std::string name = wallpaper::import_mp4(picked);
            if (!name.empty()) {
                wallpaper_file_ = name;
                wallpaper::set_source(name);
                bg_files_dirty_ = true;
                save_settings();
            }
        }
#endif
    }
#ifndef _WIN32
    ImGui::EndDisabled();
#endif

    // Background Dimming 0–90% (dark frosted tint + blur amount).
    float dim_pct = wall_dim_ * 100.0f;
    ImGui::TextUnformatted(B.bg_dim.c_str());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::SliderFloat("##wall_dim", &dim_pct, 0.0f, 90.0f, "%.0f%%")) {
        wall_dim_ = dim_pct / 100.0f;
        wallpaper::set_dim(wall_dim_);
        save_settings();
    }

    // Card Opacity 55–100% (applied to every card's ChildBg next frame).
    float op_pct = card_opacity_ * 100.0f;
    ImGui::TextUnformatted(B.bg_card.c_str());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::SliderFloat("##card_opacity", &op_pct, 55.0f, 100.0f, "%.0f%%")) {
        card_opacity_ = op_pct / 100.0f;
        save_settings();
    }
    card_end();

    // ── UI accent colour + brand presets (smoothly lerped) ───────────────
    card_begin("##accent_card");
    ImGui::TextColored(kText, "%s", B.accent_title.c_str());
    ImGui::Separator();
    ImGui::SetNextItemWidth(row_item_width(2));
    if (ImGui::ColorEdit3("##accent_rgb", accent_f_)) save_settings();
    {
        struct Preset { const char* name; float r, g, b; };
        const Preset presets[] = {
            {B.preset_emerald.c_str(), 0.0627f, 0.7255f, 0.5059f},  // #10B981
            {B.preset_crimson.c_str(), 0.8824f, 0.1137f, 0.2824f},  // #E11D48
            {B.preset_cyan.c_str(),    0.1333f, 0.8275f, 0.9333f},  // #22D3EE
            {B.preset_purple.c_str(),  0.5451f, 0.3608f, 0.9647f},  // #8B5CF6
            {B.preset_stone.c_str(),   0.6588f, 0.6353f, 0.6196f},  // #A8A29E
        };
        const float half = row_item_width(2);
        for (int i = 0; i < 5; ++i) {
            if (i % 2 == 1) ImGui::SameLine();
            if (MinecraftButton(presets[i].name, ImVec2(half, 0), mc_secondary(),
                                /*hover_tick=*/true)) {
                accent_f_[0] = presets[i].r;
                accent_f_[1] = presets[i].g;
                accent_f_[2] = presets[i].b;
                save_settings();
            }
        }
    }
    card_end();

    // ── Typography & accessibility ───────────────────────────────────────
    card_begin("##a11y_card");
    ImGui::TextColored(kText, "%s", B.typo_title.c_str());
    ImGui::Separator();

    // Font family: Modern Geometric (Poppins) ↔ Minecraft Pixel-Style
    // (PixelifySans) — both embedded, atlas swap lands between frames.
    ImGui::TextUnformatted(B.font_label.c_str());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    {
        const char* font_items[] = {B.font_modern.c_str(), B.font_pixel.c_str()};
        int fs = font_style_;
        if (ImGui::Combo("##font_style", &fs, font_items, 2)) {
            font_style_ = fs;
            font_path_ = (fs == 1) ? "embedded:pixel" : "embedded:modern";
            font_rebuild_requested_ = true;   // applied before the next frame
            save_settings();
        }
    }

    // UI Scale 85–130% (style.FontScaleMain — no atlas rebuild needed).
    float scale_pct = ui_scale_ * 100.0f;
    ImGui::TextUnformatted(B.ui_scale.c_str());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::SliderFloat("##ui_scale", &scale_pct, 85.0f, 130.0f, "%.0f%%")) {
        ui_scale_ = scale_pct / 100.0f;
        save_settings();
    }

    if (ImGui::Checkbox(B.high_contrast.c_str(), &high_contrast_))
        save_settings();
    if (ImGui::Checkbox(B.reduce_motion.c_str(), &reduce_motion_))
        save_settings();

    // UI click sounds + volume (same state as the Settings page).
    ImGui::Checkbox(B.ui_sounds.c_str(), &ui_sounds_on_);
    if (ImGui::IsItemEdited()) {
        ui_sounds::set_enabled(ui_sounds_on_);
        save_settings();
    }
    float vol_pct = ui_volume_ * 100.0f;
    ImGui::TextUnformatted(B.ui_volume.c_str());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::SliderFloat("##ui_vol_c", &vol_pct, 0.0f, 100.0f, "%.0f%%")) {
        ui_volume_ = vol_pct / 100.0f;
        ui_sounds::set_volume(ui_volume_);
        save_settings();
    }
    card_end();
}

void Launcher::handle_play_button() {
    if (config_.selected_version.empty()) {
        LOG_ERROR("No version selected");
        return;
    }
    
    // НОВЫЕ ПРОВЕРКИ ДЛЯ QUILT И NEOFORGE
    if (config_.mod_loader == ModLoader::Fabric && !version_supports_fabric(config_.selected_version)) {
        LOG_WARN("Fabric requested for unsupported Minecraft " << config_.selected_version << " — falling back to Vanilla");
        config_.mod_loader = ModLoader::Vanilla;
    }
    if (config_.mod_loader == ModLoader::Forge && !version_supports_forge(config_.selected_version)) {
        LOG_WARN("Forge requested for unsupported Minecraft " << config_.selected_version << " — falling back to Vanilla");
        config_.mod_loader = ModLoader::Vanilla;
    }
    if (config_.mod_loader == ModLoader::Quilt && !version_supports_quilt(config_.selected_version)) {
        LOG_WARN("Quilt requested for unsupported Minecraft " << config_.selected_version << " — falling back to Vanilla");
        config_.mod_loader = ModLoader::Vanilla;
    }
    if (config_.mod_loader == ModLoader::NeoForge && !version_supports_neoforge(config_.selected_version)) {
        LOG_WARN("NeoForge requested for unsupported Minecraft " << config_.selected_version << " — falling back to Vanilla");
        config_.mod_loader = ModLoader::Vanilla;
    }

    if (is_working) return;
    if (worker_.joinable()) worker_.join();

    save_settings();
    is_working = true;
    MinecraftInstaller::g_download_speed_mbps.store(0.0, std::memory_order_relaxed);
    MinecraftInstaller::g_download_eta_seconds.store(-1, std::memory_order_relaxed);
    MinecraftInstaller::g_download_checking.store(false, std::memory_order_relaxed);
    set_status(tr().preparing, 0.0f);
 
    g_active_launcher = this;
    MinecraftInstaller::set_progress_callback(&installer_progress_cb, nullptr);
 
    config_.extreme_potato = extreme_potato_;
    config_.exit_on_launch = exit_on_launch_;
    config_.jvm_flags = jvm_flags_;
    Config cfg = config_;
    bool install_mods = (config_.mod_loader == ModLoader::Fabric) &&
                        ultra_fps_checked_ &&
                        MinecraftInstaller::supportsPerformanceMods(config_.selected_version);
    const L10n* L = &tr();
 
    worker_ = std::thread([this, cfg, install_mods, L] { play_worker(cfg, install_mods, *L); });
}
 
void Launcher::play_worker(Launcher::Config cfg, bool install_mods, const L10n& L) {
    try {
    Instance* inst = instance_manager_.get_selected();
    if (!inst) {
        set_status(L.launch_failed, 0.0f);
        is_working = false;
        return;
    }
    inst->mc_version = cfg.selected_version;
    inst->memory_mb = cfg.memory_mb;
    inst->mod_loader = cfg.mod_loader;
    inst->nickname = cfg.nickname;
    inst->extreme_potato = cfg.extreme_potato;   // transient: read by launch
    inst->ensure_layout();
    inst->save();
    // Global Java/JVM settings apply only when the instance has none of its
    // own — applied AFTER save() so they never leak into instance.json.
    if (inst->java_path.empty() && !cfg.java_path.empty())
        inst->java_path = cfg.java_path;
    inst->jvm_flags = cfg.jvm_flags;            // transient: read by launch
    if (MinecraftInstaller::is_cancelled()) {
        is_working = false;
        return;
    }
    const std::string mc_version = cfg.selected_version;
    std::string launch_version = mc_version;

    // Account: offline/local by default; a Microsoft session must be valid.
    // Resolved up-front (before the slow install) so a broken session fails
    // fast with a clear message.
    JavaLauncher::AuthInfo auth;
    const bool use_ms_auth = (cfg.account_type == 1);
    if (use_ms_auth) {
        std::string auth_msg;
        if (!prepare_launch_auth(auth, auth_msg)) {
            set_status(auth_msg, 0.0f);
            is_working = false;
            return;
        }
    }

    bool install_ok = false;
 
    if (cfg.mod_loader == ModLoader::Vanilla) {
        set_status(sfmt(L.installing_vanilla, mc_version), 0.05f);
        install_ok = MinecraftInstaller::install(mc_version);
        launch_version = mc_version;
    } else if (cfg.mod_loader == ModLoader::Fabric) {
        set_status(sfmt(L.installing_fabric_for, mc_version), 0.05f);
        std::string fabric_ver = MinecraftInstaller::installFabric(mc_version);
        if (!fabric_ver.empty()) {
            install_ok = true;
            launch_version = fabric_ver;
            set_status(sfmt(L.fabric_installed, launch_version), 0.40f);
        }
    } else if (cfg.mod_loader == ModLoader::Forge) {
        set_status("Installing Forge for " + mc_version + "...", 0.05f);
        std::string forge_ver = MinecraftInstaller::installForge(mc_version);
        if (!forge_ver.empty()) {
            install_ok = true;
            launch_version = forge_ver;
            set_status("Forge installed: " + launch_version, 0.40f);
        }
    } else if (cfg.mod_loader == ModLoader::Quilt) {
        set_status("Installing Quilt for " + mc_version + "...", 0.05f);
        std::string quilt_ver = MinecraftInstaller::installQuilt(mc_version);
        if (!quilt_ver.empty()) {
            install_ok = true;
            launch_version = quilt_ver;
            set_status("Quilt installed: " + launch_version, 0.40f);
        }
    } else if (cfg.mod_loader == ModLoader::NeoForge) {
        set_status("Installing NeoForge for " + mc_version + "...", 0.05f);
        std::string neoforge_ver = MinecraftInstaller::installNeoForge(mc_version);
        if (!neoforge_ver.empty()) {
            install_ok = true;
            launch_version = neoforge_ver;
            set_status("NeoForge installed: " + launch_version, 0.40f);
        }
    }
 
    if (MinecraftInstaller::is_cancelled()) {
        is_working = false;
        return;
    }
    if (!install_ok) {
        std::string detail = MinecraftInstaller::last_error();
        if (detail.empty()) detail = "unknown error";
        std::string msg = sfmt(L.install_failed, detail);
        LOG_ERROR(msg);
        set_status(msg, 0.0f);
        is_working = false;
        return;
    }
 
    if (install_mods) {
        if (MinecraftInstaller::is_cancelled()) {
            is_working = false;
            return;
        }
        set_status(L.installing_perf_mods, 0.45f);
        if (!MinecraftInstaller::installPerformanceMods(inst->game_dir(), mc_version,
                                                        cfg.extreme_potato)) {
            set_status(L.mods_failed, 0.90f);
        }
    } else if (cfg.extreme_potato) {
        // Extreme Potato applies its aggressive options.txt even without
        // the mod pack (vanilla, unsupported versions, other loaders).
        MinecraftInstaller::apply_fps_options(inst->game_dir(), true);
    }
 
    if (MinecraftInstaller::is_cancelled()) {
        is_working = false;
        return;
    }
    set_status(sfmt(L.launching, launch_version), 0.95f);

    if (MinecraftInstaller::is_cancelled()) {
        is_working = false;
        return;
    }

    // Exit-on-launch (0 MB while playing) vs minimize-and-watch behavior.
    const bool full_exit = cfg.exit_on_launch;
    if (full_exit) hide_window_requested_ = true;
    else iconify_window_requested_ = true;

    inst->version_id = launch_version;
    inst->save();
    // Detached launch: the launcher waits only long enough to know the Java
    // process really started, then exits completely — 0 MB of RAM while the
    // game runs. On failure the window comes back with the error.
    bool launched = JavaLauncher::launch(*inst, /*wait_for_exit=*/false,
                                         use_ms_auth ? &auth : nullptr);

    if (launched) {
        if (full_exit) {
            LOG_INFO("Minecraft is running — exiting CreatorSS to free all RAM");
            should_close_ = true;
        } else {
            LOG_INFO("Minecraft is running — launcher minimized until the game closes");
            start_game_watcher();
        }
    } else {
        show_window_requested_ = true;
        set_status(L.launch_failed, 0.0f);
    }
    is_working = false;
    } catch (const std::exception& e) {
        LOG_ERROR("play_worker failed: " << e.what());
        set_status(std::string("Error: ") + e.what(), 0.0f);
        is_working = false;
    } catch (...) {
        LOG_ERROR("play_worker failed: unknown exception");
        set_status("Unknown error", 0.0f);
        is_working = false;
    }
}
 
bool Launcher::should_close() const {
    return should_close_;
}

// ── Microsoft account (device-code sign-in) ────────────────────────────────

void Launcher::start_microsoft_sign_in() {
    if (msa_state_.load() == 1) return;
    if (msa_thread_.joinable()) msa_thread_.join();
    msa_cancel_ = false;
    msa_state_ = 1;
    {
        std::lock_guard<std::mutex> lk(msa_mutex_);
        msa_message_.clear();
    }
    const std::string code_fmt = tr().ms_code_fmt;
    LOG_INFO("Microsoft sign-in: requesting device code");

    msa_thread_ = std::thread([this, code_fmt] {
        msa::DeviceCode dc;
        std::string err;
        if (!msa::start_device_code(dc, err)) {
            std::lock_guard<std::mutex> lk(msa_mutex_);
            msa_message_ = err;
            msa_state_ = 3;
            return;
        }
        {
            char buf[320];
            std::snprintf(buf, sizeof(buf), code_fmt.c_str(),
                          dc.verify_url.c_str(), dc.user_code.c_str());
            std::lock_guard<std::mutex> lk(msa_mutex_);
            msa_message_ = buf;
        }
        JavaLauncher::open_url(dc.verify_url);

        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(dc.expires_in);
        const int interval = std::max(3, dc.interval);
        while (!msa_cancel_ &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::seconds(interval));
            if (msa_cancel_) break;
            msa::Session sess;
            const msa::PollStatus st = msa::poll_device_code(dc, sess, err);
            if (st == msa::PollStatus::Pending) continue;
            if (msa_cancel_) break;
            if (st == msa::PollStatus::Success) {
                {
                    std::lock_guard<std::mutex> lk(msa_mutex_);
                    ms_session_ = std::move(sess);
                    ms_signed_in_ = true;
                    const std::string clean = sanitize_nickname(ms_session_.name);
                    if (!clean.empty())
                        std::snprintf(nickname_buf_, sizeof(nickname_buf_), "%s",
                                      clean.c_str());
                    msa_message_.clear();
                }
                msa_state_ = 2;
            } else {
                {
                    std::lock_guard<std::mutex> lk(msa_mutex_);
                    msa_message_ = err;
                }
                msa_state_ = 3;
            }
            break;
        }
        if (msa_state_.load() == 1) {
            std::lock_guard<std::mutex> lk(msa_mutex_);
            if (msa_cancel_) {
                msa_message_.clear();
                msa_state_ = 0;
            } else {
                msa_message_ = "the device code expired — try again";
                msa_state_ = 3;
            }
        }
        save_settings();
    });
}

void Launcher::cancel_microsoft_sign_in() {
    msa_cancel_ = true;
    msa_state_ = 0;
    std::lock_guard<std::mutex> lk(msa_mutex_);
    msa_message_.clear();
}

void Launcher::sign_out_microsoft() {
    msa_cancel_ = true;
    if (msa_thread_.joinable()) msa_thread_.join();
    {
        std::lock_guard<std::mutex> lk(msa_mutex_);
        ms_session_ = msa::Session{};
        ms_signed_in_ = false;
    }
    msa_state_ = 0;
    save_settings();
    LOG_INFO("Microsoft account signed out");
}

bool Launcher::prepare_launch_auth(JavaLauncher::AuthInfo& auth,
                                   std::string& msg) {
    msa::Session session;
    {
        std::lock_guard<std::mutex> lk(msa_mutex_);
        if (!ms_signed_in_) {
            msg = tr().auth_required;
            return false;
        }
        session = ms_session_;
    }
    if (!msa::mc_token_valid(session)) {
        LOG_INFO("Microsoft token expired — refreshing");
        std::string err;
        if (!msa::refresh_session(session, err)) {
            LOG_WARN("Microsoft session refresh failed: " << err);
            msg = tr().auth_expired;
            return false;
        }
        {
            std::lock_guard<std::mutex> lk(msa_mutex_);
            ms_session_ = session;
        }
        save_settings();
    }
    auth.microsoft = true;
    auth.token = session.mc_token;
    auth.user_type = "msa";
    auth.uuid = session.uuid;
    auth.name = session.name;
    return true;
}
