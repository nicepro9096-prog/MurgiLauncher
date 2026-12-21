// ── CreatorSS live .mp4 wallpaper engine ──────────────────────────────────
// See wallpaper.h for the design overview. This translation unit never
// includes GL/gl.h: it declares the handful of GL entry points it needs
// (x64 has a single calling convention, so plain cdecl prototypes match
// both opengl32.dll and libGL) and loads the GL 3.x shader API through
// glfwGetProcAddress.

#include "wallpaper.h"
#include "logger.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <cctype>
#include <iomanip>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <propidl.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#else
#include <unistd.h>
#endif

// ── GL surface (GL 1.1 core + constants) ──────────────────────────────────
extern "C" {
void glGenTextures(int n, unsigned int* textures);
void glDeleteTextures(int n, const unsigned int* textures);
void glBindTexture(unsigned int target, unsigned int texture);
void glTexParameteri(unsigned int target, unsigned int pname, int param);
void glTexImage2D(unsigned int target, int level, int internalformat,
                  int width, int height, int border, unsigned int format,
                  unsigned int type, const void* pixels);
void glPixelStorei(unsigned int pname, int param);
void glDisable(unsigned int cap);
void glViewport(int x, int y, int width, int height);
void glDrawArrays(unsigned int mode, int first, int count);
}

#define GL_TEXTURE_2D        0x0DE1
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_WRAP_S    0x2802
#define GL_TEXTURE_WRAP_T    0x2803
#define GL_LINEAR            0x2601
#define GL_CLAMP_TO_EDGE     0x812F
#define GL_RGBA              0x1908
#define GL_BGRA              0x80E1
#define GL_UNSIGNED_BYTE     0x1401
#define GL_UNPACK_ALIGNMENT  0x0CF5
#define GL_DEPTH_TEST        0x0B71
#define GL_ARRAY_BUFFER      0x8892
#define GL_STATIC_DRAW       0x88E4
#define GL_VERTEX_SHADER     0x8B31
#define GL_FRAGMENT_SHADER   0x8B30
#define GL_COMPILE_STATUS    0x8B81
#define GL_LINK_STATUS       0x8B82
#define GL_TRIANGLES         0x0004
#define GL_FLOAT             0x1406
#define GL_FALSE             0
#define GL_TRUE              1

// ── GL 3.x shader API (loaded via glfwGetProcAddress) ─────────────────────
namespace {
unsigned (*p_glCreateShader)(unsigned) = nullptr;
void (*p_glShaderSource)(unsigned, int, const char* const*, const int*) = nullptr;
void (*p_glCompileShader)(unsigned) = nullptr;
void (*p_glGetShaderiv)(unsigned, unsigned, int*) = nullptr;
void (*p_glGetShaderInfoLog)(unsigned, int, int*, char*) = nullptr;
unsigned (*p_glCreateProgram)() = nullptr;
void (*p_glAttachShader)(unsigned, unsigned) = nullptr;
void (*p_glLinkProgram)(unsigned) = nullptr;
void (*p_glGetProgramiv)(unsigned, unsigned, int*) = nullptr;
void (*p_glGetProgramInfoLog)(unsigned, int, int*, char*) = nullptr;
void (*p_glUseProgram)(unsigned) = nullptr;
void (*p_glDeleteShader)(unsigned) = nullptr;
void (*p_glDeleteProgram)(unsigned) = nullptr;
int (*p_glGetUniformLocation)(unsigned, const char*) = nullptr;
void (*p_glUniform1i)(int, int) = nullptr;
void (*p_glUniform1f)(int, float) = nullptr;
void (*p_glUniform2f)(int, float, float) = nullptr;
void (*p_glGenBuffers)(int, unsigned*) = nullptr;
void (*p_glDeleteBuffers)(int, const unsigned*) = nullptr;
void (*p_glBindBuffer)(unsigned, unsigned) = nullptr;
void (*p_glBufferData)(unsigned, long long, const void*, unsigned) = nullptr;
void (*p_glGenVertexArrays)(int, unsigned*) = nullptr;
void (*p_glBindVertexArray)(unsigned) = nullptr;
void (*p_glVertexAttribPointer)(unsigned, int, unsigned, unsigned char, int, const void*) = nullptr;
void (*p_glEnableVertexAttribArray)(unsigned) = nullptr;

template <typename T>
bool load(T& fn, const char* name) {
    fn = reinterpret_cast<T>(glfwGetProcAddress(name));
    return fn != nullptr;
}

bool load_gl_procs() {
    bool ok = true;
    ok &= load(p_glCreateShader, "glCreateShader");
    ok &= load(p_glShaderSource, "glShaderSource");
    ok &= load(p_glCompileShader, "glCompileShader");
    ok &= load(p_glGetShaderiv, "glGetShaderiv");
    ok &= load(p_glGetShaderInfoLog, "glGetShaderInfoLog");
    ok &= load(p_glCreateProgram, "glCreateProgram");
    ok &= load(p_glAttachShader, "glAttachShader");
    ok &= load(p_glLinkProgram, "glLinkProgram");
    ok &= load(p_glGetProgramiv, "glGetProgramiv");
    ok &= load(p_glGetProgramInfoLog, "glGetProgramInfoLog");
    ok &= load(p_glUseProgram, "glUseProgram");
    ok &= load(p_glDeleteShader, "glDeleteShader");
    ok &= load(p_glDeleteProgram, "glDeleteProgram");
    ok &= load(p_glGetUniformLocation, "glGetUniformLocation");
    ok &= load(p_glUniform1i, "glUniform1i");
    ok &= load(p_glUniform1f, "glUniform1f");
    ok &= load(p_glUniform2f, "glUniform2f");
    ok &= load(p_glGenBuffers, "glGenBuffers");
    ok &= load(p_glDeleteBuffers, "glDeleteBuffers");
    ok &= load(p_glBindBuffer, "glBindBuffer");
    ok &= load(p_glBufferData, "glBufferData");
    ok &= load(p_glGenVertexArrays, "glGenVertexArrays");
    ok &= load(p_glBindVertexArray, "glBindVertexArray");
    ok &= load(p_glVertexAttribPointer, "glVertexAttribPointer");
    ok &= load(p_glEnableVertexAttribArray, "glEnableVertexAttribArray");
    return ok;
}

const char* kVertSrc = R"(#version 330
layout(location = 0) in vec2 a_pos;
out vec2 v_uv;
void main() {
    v_uv = vec2((a_pos.x + 1.0) * 0.5, 1.0 - (a_pos.y + 1.0) * 0.5);
    gl_Position = vec4(a_pos, 0.0, 1.0);
}
)";

// One program, three sources: u_mode 0 = .mp4 texture (9-tap blur +
// frosted dim), u_mode 1 = procedural animated Minecraft shader-meadow,
// u_mode 2 = flat dark-glass placeholder (mp4 selected, no frame yet).
const char* kFragSrc = R"(#version 330
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_tex;
uniform int u_mode;
uniform float u_time;
uniform float u_dim;     // 0 .. 0.9 dark tint
uniform float u_blur;    // blur radius in texels (< 0.5 = sharp)
uniform vec2 u_texel;

float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }

vec4 video_color() {
    if (u_blur < 0.5) return texture(u_tex, v_uv);
    vec4 c = vec4(0.0);
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
            c += texture(u_tex, v_uv + vec2(float(x), float(y)) * u_texel * u_blur);
    return c / 9.0;
}

vec3 meadow() {
    vec2 uv = v_uv;
    const float horizon = 0.52;
    vec3 col;
    if (uv.y < horizon) {
        // dusk sky gradient
        float k = uv.y / horizon;
        col = mix(vec3(0.050, 0.065, 0.105), vec3(0.095, 0.135, 0.195), k);
        // slow blocky clouds
        vec2 cell = floor(vec2(uv.x + u_time * 0.010, uv.y * 1.7) * vec2(26.0, 12.0));
        if (hash(cell) > 0.87 && uv.y < horizon * 0.62)
            col = mix(col, vec3(0.155, 0.175, 0.215), 0.75);
        // square "sun" glow
        vec2 d = uv - vec2(0.72, 0.24);
        if (abs(d.x) < 0.035 && abs(d.y) < 0.045)
            col = mix(col, vec3(0.92, 0.86, 0.62), 0.85);
    } else {
        float k = (uv.y - horizon) / (1.0 - horizon);
        float sway = sin(u_time * 0.9 + uv.x * 24.0) * 0.0035;
        vec2 guv = vec2(uv.x + sway, uv.y);
        vec2 cell = floor(guv * vec2(52.0, 28.0));
        float h = hash(cell);
        if (k < 0.14) {
            // grass cap — per-block hue + sparkle blades
            col = mix(vec3(0.115, 0.300, 0.090), vec3(0.235, 0.510, 0.155), h);
            if (hash(cell + 7.0) > 0.93) col *= 1.30;
        } else {
            // dirt with stone flecks, darker with depth
            col = mix(vec3(0.150, 0.105, 0.075), vec3(0.225, 0.160, 0.110), h);
            if (hash(cell + 29.0) > 0.90) col = vec3(0.100, 0.100, 0.110);
            col *= 1.0 - k * 0.50;
        }
    }
    return col;
}

void main() {
    vec3 col;
    if (u_mode == 2) {
        // mp4 selected but no frame yet — flat dark glass, never grass.
        col = vec3(0.047, 0.055, 0.075);
    } else if (u_mode == 0) {
        col = video_color().rgb;
    } else {
        col = meadow();
    }
    vec2 p = v_uv * 2.0 - 1.0;
    col *= 1.0 - dot(p, p) * 0.20;                // vignette keeps text readable
    col = mix(col, vec3(0.020, 0.020, 0.030), u_dim);  // frosted tint
    frag = vec4(col, 1.0);
}
)";

unsigned g_prog = 0, g_vao = 0, g_vbo = 0, g_tex = 0;
int u_tex = -1, u_mode = -1, u_time = -1, u_dim = -1, u_blur = -1, u_texel = -1;
bool g_gl_ok = false;

unsigned compile(unsigned type, const char* src) {
    unsigned s = p_glCreateShader(type);
    p_glShaderSource(s, 1, &src, nullptr);
    p_glCompileShader(s);
    int ok = 0;
    p_glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        int len = 0;
        p_glGetShaderInfoLog(s, sizeof(log), &len, log);
        LOG_ERROR("wallpaper shader compile failed: " << std::string(log, len));
        p_glDeleteShader(s);
        return 0;
    }
    return s;
}

// ── Shared state ──────────────────────────────────────────────────────────
std::atomic<bool> g_enabled{true};
std::atomic<bool> g_playing{false};      // decode pacing allowed
std::atomic<bool> g_reduce_motion{false};
std::atomic<bool> g_decoding{false};     // video thread actively reading
float g_dim = 0.35f;
std::string g_source;                    // "" = procedural meadow (guarded)
std::mutex g_src_mtx;

// Latest decoded frame: decode thread writes `pending`, render thread swaps
// it into `front` — GL upload never races the decoder.
std::mutex g_frame_mtx;
std::vector<unsigned char> g_pending, g_front;
int g_fw = 0, g_fh = 0;
bool g_dirty = false;                    // pending holds a new frame
std::atomic<bool> g_video_ok{false};      // decoder healthy (render may use tex)
std::atomic<bool> g_video_failed{false};  // mp4 present but undecodable → meadow

std::filesystem::path exe_dir() {
#ifdef _WIN32
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::filesystem::path(buf).parent_path();
#else
    std::error_code ec;
    auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::current_path() : p.parent_path();
#endif
}
} // namespace

// ═══════════════════════════════════════════════════════════════════════
// Windows Media Foundation decoder (IMFSourceReader → BGRA frames)
// ═══════════════════════════════════════════════════════════════════════
#ifdef _WIN32
namespace {
struct Decoder {
    std::thread th;
    std::mutex mtx;
    std::condition_variable cv;
    bool stop = false;
    bool pause = true;
    bool reload = false;
    std::filesystem::path file;          // absolute path of current .mp4
    bool mf_started = false;

    void start() {
        th = std::thread([this] { run(); });
    }
    void request(const std::filesystem::path& path) {
        {
            std::lock_guard<std::mutex> lk(mtx);
            file = path;
            reload = true;
        }
        cv.notify_all();
    }
    void set_pause(bool p) {
        {
            std::lock_guard<std::mutex> lk(mtx);
            pause = p;
        }
        cv.notify_all();
    }
    void finish() {
        {
            std::lock_guard<std::mutex> lk(mtx);
            stop = true;
        }
        cv.notify_all();
        if (th.joinable()) th.join();
        if (mf_started) {
            MFShutdown();
            mf_started = false;
        }
    }

    static std::wstring file_url(const std::filesystem::path& p) {
        // percent-encode everything outside printable ASCII + spaces
        const std::wstring raw = p.wstring();
        std::wstring out = L"file:///";
        for (wchar_t wc : raw) {
            if (wc == L'\\') { out += L'/'; continue; }
            if (wc == L' ') { out += L"%20"; continue; }
            if (wc >= 0x20 && wc < 0x7F) { out += (wchar_t)wc; continue; }
            // UTF-8 encode then percent
            unsigned int cp = (unsigned int)wc;
            unsigned char utf8[4];
            int n = 0;
            if (cp < 0x80) { utf8[0] = (unsigned char)cp; n = 1; }
            else if (cp < 0x800) {
                utf8[0] = (unsigned char)(0xC0 | (cp >> 6));
                utf8[1] = (unsigned char)(0x80 | (cp & 0x3F));
                n = 2;
            } else if (cp < 0x10000) {
                utf8[0] = (unsigned char)(0xE0 | (cp >> 12));
                utf8[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
                utf8[2] = (unsigned char)(0x80 | (cp & 0x3F));
                n = 3;
            } else {
                utf8[0] = (unsigned char)(0xF0 | (cp >> 18));
                utf8[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
                utf8[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
                utf8[3] = (unsigned char)(0x80 | (cp & 0x3F));
                n = 4;
            }
            static const wchar_t* hex = L"0123456789ABCDEF";
            for (int i = 0; i < n; ++i) {
                out += L'%';
                out += hex[utf8[i] >> 4];
                out += hex[utf8[i] & 0xF];
            }
        }
        return out;
    }

    // Opens reader + RGB32 output type. Returns null on failure.
    IMFSourceReader* open(const std::wstring& url) {
        IMFSourceReader* r = nullptr;
        HRESULT hr = MFCreateSourceReaderFromURL(url.c_str(), nullptr, &r);
        if (FAILED(hr) || !r) {
            LOG_ERROR("wallpaper: MFCreateSourceReaderFromURL failed (hr="
                      << std::hex << (unsigned)hr << ")");
            return nullptr;
        }
        // Video only — no audio decode (zero overhead).
        r->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
        r->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);

        IMFMediaType* mt = nullptr;
        if (FAILED(r->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &mt)) || !mt) {
            LOG_ERROR("wallpaper: no video stream in file");
            r->Release();
            return nullptr;
        }
        mt->Release();

        MFCreateMediaType(&mt);
        mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        mt->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
        // MinGW/Windows SDK: SetCurrentMediaType(stream, reserved, type)
        hr = r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,
                                    nullptr, mt);
        if (FAILED(hr)) {
            // Some decoders reject the ALL_SAMPLES_INDEPENDENT hint for
            // RGB32 output — retry with the plain subtype only.
            mt->Release();
            MFCreateMediaType(&mt);
            mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
            hr = r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,
                                        nullptr, mt);
        }
        mt->Release();
        if (FAILED(hr)) {
            LOG_ERROR("wallpaper: SetCurrentMediaType(RGB32) failed (hr=" << std::hex << (unsigned)hr << ")");
            r->Release();
            return nullptr;
        }
        return r;
    }

    void run() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_FULL))) {
            LOG_ERROR("wallpaper: MFStartup failed");
            CoUninitialize();
            return;
        }
        mf_started = true;

        IMFSourceReader* reader = nullptr;
        int fw = 0, fh = 0;
        INT32 stride = 0;
        bool opened = false;
        std::filesystem::path cur_file;

        // pacing clock
        using clock = std::chrono::steady_clock;
        clock::time_point start = clock::now();
        long long last_hns = 0;

        auto close_reader = [&]() {
            if (reader) { reader->Release(); reader = nullptr; }
            opened = false;
            g_video_ok = false;
            g_decoding = false;
        };

        while (true) {
            std::unique_lock<std::mutex> lk(mtx);
            // Park only when there is truly nothing to do: stopped, a fresh
            // file pending, paused, or no file open. The `(!pause && opened)`
            // predicate wakes on resume-from-pause, blocks (instead of
            // busy-spinning) when idle, and during active playback the wait
            // is skipped entirely so g_decoding stays true and the render
            // loop keeps polling for new frames.
            if (!stop && !reload && (pause || !opened)) {
                g_decoding = false;      // parked until the next read burst
                cv.wait(lk, [&] { return stop || reload || (!pause && opened); });
            }
            if (stop) break;
            if (reload) {
                reload = false;
                close_reader();
                cur_file = file;
                if (!cur_file.empty()) {
                    reader = open(file_url(cur_file));
                    if (reader) {
                        IMFMediaType* mt = nullptr;
                        if (SUCCEEDED(reader->GetCurrentMediaType(
                                MF_SOURCE_READER_FIRST_VIDEO_STREAM, &mt)) && mt) {
                            UINT64 size = 0;
                            mt->GetUINT64(MF_MT_FRAME_SIZE, &size);
                            fw = (int)(size >> 32);
                            fh = (int)(size & 0xFFFFFFFFu);
                            stride = (INT32)MFGetAttributeUINT32(
                                mt, MF_MT_DEFAULT_STRIDE, (UINT32)(fw * 4));
                            mt->Release();
                        }
                        if (fw > 0 && fh > 0) {
                            opened = true;
                            g_video_ok.store(true);
                            g_video_failed.store(false);
                            LOG_INFO("wallpaper: decoding " << cur_file << " ("
                                     << fw << "x" << fh << ")");
                        } else {
                            close_reader();
                            g_video_failed.store(true);   // no usable video stream
                        }
                    } else {
                        g_video_failed.store(true);       // mp4 present but undecodable
                    }
                } else {
                    g_video_failed.store(false);          // meadow mode, nothing selected
                }
                start = clock::now();
                last_hns = 0;
            }
            if (!opened || pause) continue;
            g_decoding = true;
            lk.unlock();

            // ── read + pace one frame ────────────────────────────────────
            DWORD actual = 0, flags = 0;
            LONGLONG ts = 0;
            IMFSample* sample = nullptr;
            g_decoding = true;
            HRESULT hr = reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
                                            &actual, &flags, &ts, &sample);
            if (FAILED(hr)) {
                LOG_ERROR("wallpaper: ReadSample failed (hr=" << std::hex << (unsigned)hr << ")");
                std::lock_guard<std::mutex> lk2(mtx);
                close_reader();
                g_video_failed.store(true);   // decoder died → meadow fallback
                continue;
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                PROPVARIANT v;
                PropVariantInit(&v);
                v.vt = VT_I8;
                v.hVal.QuadPart = 0;
                static const GUID kGuidNull = {0, 0, 0, {0, 0, 0, 0, 0, 0, 0, 0}};
                reader->SetCurrentPosition(kGuidNull, v);  // rewind to 0
                PropVariantClear(&v);
                start = clock::now();
                last_hns = 0;
                if (sample) sample->Release();
                continue;
            }
            if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
                // decoder renegotiated — refresh geometry
                IMFMediaType* mt = nullptr;
                if (SUCCEEDED(reader->GetCurrentMediaType(
                        MF_SOURCE_READER_FIRST_VIDEO_STREAM, &mt)) && mt) {
                    UINT64 size = 0;
                    mt->GetUINT64(MF_MT_FRAME_SIZE, &size);
                    fw = (int)(size >> 32);
                    fh = (int)(size & 0xFFFFFFFFu);
                    stride = (INT32)MFGetAttributeUINT32(
                        mt, MF_MT_DEFAULT_STRIDE, (UINT32)(fw * 4));
                    mt->Release();
                }
            }

            if (sample) {
                if (ts > 0) last_hns = ts;
                IMFMediaBuffer* buf = nullptr;
                if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
                    BYTE* data = nullptr;
                    DWORD max_len = 0, len = 0;
                    if (SUCCEEDED(buf->Lock(&data, &max_len, &len)) && data) {
                        const int w = fw, h = fh;
                        int abs_stride = stride >= 0 ? stride : -stride;
                        if (abs_stride <= 0) abs_stride = w * 4;   // driver reported 0
                        if (w > 0 && h > 0 && len >= (DWORD)(abs_stride * h)) {
                            std::vector<unsigned char> frame((size_t)w * h * 4);
                            // stride >= 0 → top-down; < 0 → bottom-up DIB rows
                            for (int y = 0; y < h; ++y) {
                                const BYTE* row =
                                    stride >= 0 ? data + (size_t)y * abs_stride
                                                : data + (size_t)(h - 1 - y) * abs_stride;
                                std::memcpy(frame.data() + (size_t)y * w * 4, row, (size_t)w * 4);
                            }
                            {
                                std::lock_guard<std::mutex> lk2(g_frame_mtx);
                                g_pending.swap(frame);
                                g_fw = w;
                                g_fh = h;
                                g_dirty = true;
                            }
                        }
                        buf->Unlock();
                    }
                    buf->Release();
                }
                sample->Release();
            }

            // pacing: MF decodes as fast as it can — sleep to realtime
            if (last_hns > 0) {
                const auto target =
                    start + std::chrono::microseconds(last_hns / 10);
                const auto now = clock::now();
                if (target > now && target - now < std::chrono::seconds(5))
                    std::this_thread::sleep_until(target);
            }
        }
        close_reader();
        if (mf_started) { MFShutdown(); mf_started = false; }
        CoUninitialize();
    }
};

Decoder g_dec;
bool g_dec_started = false;
} // namespace
#endif // _WIN32

// ═══════════════════════════════════════════════════════════════════════
namespace wallpaper {

std::filesystem::path backgrounds_dir() {
    return exe_dir() / "backgrounds";
}

std::vector<std::string> list() {
    std::vector<std::string> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(backgrounds_dir(), ec);
         !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        std::string name = it->path().filename().string();
        std::string low = name;
        std::transform(low.begin(), low.end(), low.begin(),
                       [](unsigned char c) { return (char)std::tolower(c); });
        if (low.size() > 4 && low.compare(low.size() - 4, 4, ".mp4") == 0)
            out.push_back(name);
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool init() {
    std::error_code ec;
    std::filesystem::create_directories(backgrounds_dir(), ec);

    if (!load_gl_procs()) {
        LOG_ERROR("wallpaper: missing GL 3.x entry points — background disabled");
        return false;
    }
    unsigned vs = compile(GL_VERTEX_SHADER, kVertSrc);
    unsigned fs = compile(GL_FRAGMENT_SHADER, kFragSrc);
    if (!vs || !fs) return false;
    g_prog = p_glCreateProgram();
    p_glAttachShader(g_prog, vs);
    p_glAttachShader(g_prog, fs);
    p_glLinkProgram(g_prog);
    int ok = 0;
    p_glGetProgramiv(g_prog, GL_LINK_STATUS, &ok);
    p_glDeleteShader(vs);
    p_glDeleteShader(fs);
    if (!ok) {
        char log[2048];
        int len = 0;
        p_glGetProgramInfoLog(g_prog, sizeof(log), &len, log);
        LOG_ERROR("wallpaper: program link failed: " << std::string(log, len));
        return false;
    }
    u_tex = p_glGetUniformLocation(g_prog, "u_tex");
    u_mode = p_glGetUniformLocation(g_prog, "u_mode");
    u_time = p_glGetUniformLocation(g_prog, "u_time");
    u_dim = p_glGetUniformLocation(g_prog, "u_dim");
    u_blur = p_glGetUniformLocation(g_prog, "u_blur");
    u_texel = p_glGetUniformLocation(g_prog, "u_texel");

    const float quad[] = {-1.f, -1.f, 1.f, -1.f, 1.f, 1.f,
                          -1.f, -1.f, 1.f, 1.f, -1.f, 1.f};
    p_glGenVertexArrays(1, &g_vao);
    p_glGenBuffers(1, &g_vbo);
    p_glBindVertexArray(g_vao);
    p_glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    p_glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    p_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
    p_glEnableVertexAttribArray(0);
    p_glBindVertexArray(0);

    glGenTextures(1, &g_tex);
    glBindTexture(GL_TEXTURE_2D, g_tex);
    const unsigned char white[4] = {255, 255, 255, 255};
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    g_gl_ok = true;
    LOG_INFO("wallpaper: GL background ready");
    return true;
}

void shutdown() {
#ifdef _WIN32
    if (g_dec_started) {
        g_dec.finish();
        g_dec_started = false;
    }
#endif
    if (g_gl_ok) {
        if (g_tex) glDeleteTextures(1, &g_tex);
        if (g_vbo) p_glDeleteBuffers(1, &g_vbo);   // VAO dies with the context
        if (g_prog) p_glDeleteProgram(g_prog);
        g_tex = g_vbo = g_vao = g_prog = 0;
        g_gl_ok = false;
    }
}

void set_enabled(bool on) { g_enabled = on; }
bool enabled() { return g_enabled; }

void set_source(const std::string& name) {
    {
        std::lock_guard<std::mutex> lk(g_src_mtx);
        if (g_source == name) return;
        g_source = name;
    }
#ifdef _WIN32
    if (!g_dec_started) {
        g_dec_started = true;
        g_dec.start();
    }
    if (name.empty()) {
        g_dec.request(std::filesystem::path());   // stop decoding, idle thread
    } else {
        g_dec.request(backgrounds_dir() / name);
    }
#else
    // No Media Foundation outside Windows: an mp4 selection falls back to
    // the procedural meadow instead of the dark-glass placeholder.
    g_video_failed.store(!name.empty());
    (void)name;
#endif
}

std::string source() {
    std::lock_guard<std::mutex> lk(g_src_mtx);
    return g_source;
}

void set_playing(bool play) {
    if (g_playing.exchange(play) != play) {
#ifdef _WIN32
        if (g_dec_started) g_dec.set_pause(!play);
#endif
    }
}

bool decoding() { return g_decoding; }

void set_dim(float d) { g_dim = std::max(0.0f, std::min(0.9f, d)); }
float dim() { return g_dim; }

void set_reduce_motion(bool on) { g_reduce_motion = on; }

bool animating() {
    if (!g_enabled) return false;
    if (!g_playing.load()) return false;      // unfocused/hidden → fully static
    std::string src;
    {
        std::lock_guard<std::mutex> lk(g_src_mtx);
        src = g_source;
    }
    if (!src.empty() && g_video_ok) return g_decoding.load();  // paused = static
    return !g_reduce_motion.load();               // meadow animates unless reduced
}

std::filesystem::path pick_mp4_dialog() {
#ifdef _WIN32
    wchar_t file[MAX_PATH] = L"";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrFilter = L"MP4 video (*.mp4)\0*.mp4\0All files (*.*)\0*.*\0";
    ofn.nFilterIndex = 1;
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) return std::filesystem::path(file);
    return {};
#else
    return {};
#endif
}

std::string import_mp4(const std::filesystem::path& from) {
    std::error_code ec;
    if (from.empty() || !std::filesystem::exists(from, ec)) return {};
    std::filesystem::create_directories(backgrounds_dir(), ec);
    std::string name = from.filename().string();
    std::filesystem::path dst = backgrounds_dir() / name;
    if (std::filesystem::equivalent(from, dst, ec)) return name;
    // avoid clobbering a different file with the same name
    int n = 1;
    while (std::filesystem::exists(dst, ec)) {
        dst = backgrounds_dir() / (from.stem().string() + "_" +
                                   std::to_string(n++) + from.extension().string());
    }
    std::filesystem::copy_file(from, dst,
                               std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        LOG_ERROR("wallpaper: import failed: " << ec.message());
        return {};
    }
    LOG_INFO("wallpaper: imported " << dst.filename().string());
    return dst.filename().string();
}

void render(int fb_w, int fb_h, double t) {
    if (!g_gl_ok || fb_w <= 0 || fb_h <= 0) return;

    bool video_selected = false;
    {
        std::lock_guard<std::mutex> lk(g_src_mtx);
        video_selected = !g_source.empty();
    }

    int w = 0, h = 0;
    bool upload = false;
    {
        std::lock_guard<std::mutex> lk(g_frame_mtx);
        if (g_dirty) {
            g_front.swap(g_pending);
            g_dirty = false;
            upload = true;
        }
        w = g_fw;
        h = g_fh;
    }
    if (upload && w > 0 && h > 0 && !g_front.empty()) {
        glBindTexture(GL_TEXTURE_2D, g_tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_BGRA,
                     GL_UNSIGNED_BYTE, g_front.data());
        glBindTexture(GL_TEXTURE_2D, 0);
    }

    const bool use_video = video_selected && g_video_ok && w > 0 && h > 0;
    // 0 = live video · 1 = meadow (no mp4 / undecodable) · 2 = mp4 selected
    // but no frame yet (flat dark glass — grass is never drawn over a video).
    int mode = 1;
    if (video_selected) mode = use_video ? 0 : (g_video_failed ? 1 : 2);
    const float t_eff = g_reduce_motion ? 0.0f : (float)t;

    glDisable(GL_DEPTH_TEST);
    glViewport(0, 0, fb_w, fb_h);
    p_glUseProgram(g_prog);
    glBindTexture(GL_TEXTURE_2D, g_tex);
    p_glUniform1i(u_tex, 0);
    p_glUniform1i(u_mode, mode);
    p_glUniform1f(u_time, t_eff);
    p_glUniform1f(u_dim, g_dim);
    // blur scales with dimming: sharp at 0%, soft frosted glass at 90%
    p_glUniform1f(u_blur, mode == 0 ? (0.4f + g_dim * 5.0f) : 0.0f);
    p_glUniform2f(u_texel, w > 0 ? 1.0f / (float)w : 0.0f,
                  h > 0 ? 1.0f / (float)h : 0.0f);
    p_glBindVertexArray(g_vao);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    p_glBindVertexArray(0);
    p_glUseProgram(0);
}

} // namespace wallpaper
