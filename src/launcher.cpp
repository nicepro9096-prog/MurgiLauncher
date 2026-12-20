#include "launcher.h"
#include "version_manager.h"
#include "java_launcher.h"
#include "MinecraftInstaller.h"
#include "paths.h"
#include "curl_tls.h"
#include "logger.h"
 
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>
#include <GLFW/glfw3.h>
#include <GL/gl.h>
 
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
// [Murgi] UI polish layer: theme palette, frame-rate-independent hover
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
const ImVec4 kAccent    (0.8824f, 0.1137f, 0.2824f, 1.0f); // #E11D48
const ImVec4 kAccentHi  (0.9843f, 0.4431f, 0.5216f, 1.0f); // #FB7185
const ImVec4 kAccentDk  (0.6863f, 0.0902f, 0.2196f, 1.0f); // pressed crimson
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

inline float ease_t(float cur, bool target, float dt) {
    const float k = 1.0f - std::exp(-14.0f * dt);
    return cur + ((target ? 1.0f : 0.0f) - cur) * k;
}

bool SmoothButton(const char* label, const ImVec4& base, const ImVec4& hov,
                  const ImVec4& act, const ImVec2& size = ImVec2(0, 0)) {
    const ImGuiID id = ImGui::GetID(label);
    float t = 0.0f;
    for (const auto& p : g_btn_anim)
        if (p.first == id) { t = p.second; break; }

    ImGui::PushStyleColor(ImGuiCol_Button,        mix4(base, hov, t));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, mix4(hov, brighten(hov), t));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  mix4(act, brighten(act, 0.10f), t));
    const bool pressed = ImGui::Button(label, size);
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
    const float nt = ease_t(t, hot, ImGui::GetIO().DeltaTime);
    if (std::fabs(nt - (hot ? 1.0f : 0.0f)) > 0.02f) g_ui_anim = true;
    bool found = false;
    for (auto& p : g_btn_anim)
        if (p.first == id) { p.second = nt; found = true; break; }
    if (!found) g_btn_anim.emplace_back(id, nt);
    if (g_btn_anim.size() > 256) {
        g_btn_anim.erase(std::remove_if(g_btn_anim.begin(), g_btn_anim.end(),
            [](const std::pair<ImGuiID, float>& p) { return p.second < 0.01f; }),
            g_btn_anim.end());
    }
    ImGui::PopStyleColor(3);
    return pressed;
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
        const float k = 1.0f - std::exp(-16.0f * ImGui::GetIO().DeltaTime);
        ImGui::SetScrollY(cur + (g_ss.target - cur) * k);
        g_ui_anim = true;
    } else {
        g_ss.target = cur;   // settled — stop animating
    }
}

// Rounded slate card: bordered, padded, auto-height — content never clips.
bool card_begin(const char* id, const ImVec2& pad = ImVec2(18, 14)) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, pad);
    return ImGui::BeginChild(id, ImVec2(0, 0),
                             ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
}
void card_end() {
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::Dummy(ImVec2(0, 4));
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
                "Murgi Launcher", "Language", "Nickname", "Version", "Mod Loader:",
            "Ultra FPS Profile (one-click)",
        "One-click Fabric performance pack from Modrinth: Sodium, Lithium,\nFerriteCore, ImmediatelyFast, Entity Culling, ModernFix,\nBadOptimizations, More Culling, Noisium, Dynamic FPS\n(+ Fabric API). Every launch also rewrites options.txt for max FPS\non Intel/iGPUs: render distance 6, simulation distance 5, VSync off,\nsmooth lighting off, particles minimal, entity shadows off.",
             "Mods require the Fabric loader (select it above)",
         "Vanilla Minecraft cannot load mods.\nSwitch Mod Loader to Fabric to enable mods.",
              "My Mods", "Mods folder for this Fabric version.\nDrop your .jar files here — they load on launch.\nEach Minecraft version has its own folder — no mod conflicts.",
         "Fabric for %s is not installed yet — press Play first", "Resource Packs",
                 "Shared resource packs folder (~/.minecraft/resourcepacks).\nDownload a resource pack .zip and put it here —\nit will appear in the in-game resource pack list.",
          "Memory allocation:", "Selected: %d MB", "PLAY MURGI", "Ready", "Preparing...",
           "Installing Vanilla %s...", "Installing Fabric for %s...", "Fabric installed: %s",
               "Installation failed: %s", "Installing Ultra FPS mod pack...",
                  "Mods failed (see terminal), launching without them", "Launching %s...",
         "Game launched!", "Launch failed! Check the terminal.",
          "TTF font not found - Russian UI would show question marks (staying English)",
         "Invalid characters removed (A-Z, a-z, 0-9, _ only)",
         "Failed to load versions. Check your internet connection.",
         "The version list is empty. Click Reload to retry.\nIf the problem persists, see murgi.log.\nOn Windows, make sure cacert.pem is next to the .exe.",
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
        "Play", "Versions", "FPS Mods", "Console",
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
                "Murgi Launcher", "Язык", "Никнейм", "Версия", "Загрузчик модов:",
            "Ultra FPS Profile (в один клик)",
        "Один клик — пакет оптимизации Fabric с Modrinth: Sodium, Lithium,\nFerriteCore, ImmediatelyFast, Entity Culling, ModernFix,\nBadOptimizations, More Culling, Noisium, Dynamic FPS\n(+ Fabric API). Каждый запуск переписывает options.txt под максимум FPS\nна встроенной графике: рендер 6, симуляция 5, VSync выключен,\nплавное освещение выкл., частицы минимум, тени сущностей выкл.",
             "Моды требуют загрузчик Fabric (выберите выше)",
         "Ванильный Minecraft не умеет загружать моды.\nПереключите Mod Loader на Fabric.",
              "Мои моды", "Папка модов этой Fabric-версии.\nКидайте сюда свои .jar — они загрузятся при запуске.\nУ каждой версии своя папка — моды не конфликтуют.",
         "Fabric для %s ещё не установлена — сначала нажмите Play", "Ресурспаки",
                 "Общая папка ресурспаков (~/.minecraft/resourcepacks).\nСкачайте .zip ресурспака и положите сюда —\nон появится в списке в настройках игры.",
          "Выделение памяти:", "Выбрано: %d МБ", "ИГРАТЬ MURGI", "Готов к запуску", "Подготовка...",
           "Установка Vanilla %s...", "Установка Fabric для %s...", "Fabric установлена: %s",
               "Ошибка установки: %s", "Установка пакета Ultra FPS...",
                  "Моды не установились (см. терминал), запускаю без них", "Запуск %s...",
         "Игра запущена!", "Ошибка запуска! Проверьте терминал.",
          "Не найден TTF-шрифт — русский интерфейс покажет вопросики (остаюсь на английском)",
         "Убраны недопустимые символы (только A-Z, a-z, 0-9, _)",
         "Не удалось загрузить список версий. Проверьте подключение к интернету.",
         "Список версий пуст. Нажмите Reload, чтобы повторить.\nЕсли проблема повторяется — смотрите murgi.log.\nНа Windows убедитесь, что cacert.pem лежит рядом с .exe.",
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
        "Играть", "Версии", "FPS Моды", "Консоль",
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
    MinecraftInstaller::request_cancel();
    msa_cancel_ = true;
    if (msa_thread_.joinable()) msa_thread_.join();
    if (reload_thread_.joinable()) reload_thread_.join();
    if (worker_.joinable()) worker_.join();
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

    window_ = glfwCreateWindow(900, 600, "Murgi Launcher", nullptr, nullptr);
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
    setup_imgui(std::max(scale_x, scale_y));
    glfwSetWindowContentScaleCallback(window_, [](GLFWwindow*, float sx, float sy) {
        if (g_active_launcher) g_active_launcher->handle_content_scale(sx, sy);
    });
    load_settings();
 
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
 
void Launcher::setup_imgui(float dpi_scale) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();

    // [Murgi] theme: generous padding, rounded cards (8f windows / 6f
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
    for (const char* path : kFontCandidates) {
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
    ImFont* f = io.Fonts->AddFontFromFileTTF(font_path_.c_str(), font_px, nullptr,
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
 
void Launcher::render() {
    // [Murgi] Idle-CPU gate: while nothing is animating or downloading,
    // block on GLFW events instead of polling at full frame rate — idle
    // CPU stays near 0% and input still wakes the loop instantly.
    const bool busy = is_working.load(std::memory_order_relaxed) ||
                      ui_anim_active_ ||
                      reload_requested_.load(std::memory_order_relaxed) ||
                      reload_ready_.load(std::memory_order_relaxed) ||
                      msa_state_.load(std::memory_order_relaxed) == 1;
    if (busy) glfwPollEvents();
    else glfwWaitEventsTimeout(0.1);

    if (hide_window_requested_.exchange(false)) {
        glfwHideWindow(window_);
    }
    if (show_window_requested_.exchange(false)) {
        glfwShowWindow(window_);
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
 
void Launcher::draw_ui() {
    using namespace ui_polish;
    const L10n& L = tr();
    g_ui_anim = false;
    g_ss.reg = false;

    // The main window fills the GLFW client area; every page below lays
    // itself out from the space actually available each frame.
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize, ImGuiCond_Always);
    ImGui::Begin("##launcher_main", nullptr,
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse);

    // ── Left sidebar ─────────────────────────────────────────────────────
    const float side_w = 168.0f;
    ImGui::BeginChild("##sidebar", ImVec2(side_w, 0), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    {
        ImGui::PushStyleColor(ImGuiCol_Text, kAccent);
        ImGui::TextUnformatted("Murgi");
        ImGui::PopStyleColor();
        ImGui::TextDisabled("LAUNCHER");
        ImGui::Dummy(ImVec2(0, 8));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0, 8));

        const char* labels[5] = {L.tab_play.c_str(), L.tab_versions.c_str(),
                                 L.tab_fps.c_str(), L.tab_console.c_str(),
                                 L.settings.c_str()};
        for (int i = 0; i < 5; ++i) {
            const bool sel = (page_ == static_cast<UiPage>(i));
            const ImVec4 base = sel ? kAccent   : kCard;
            const ImVec4 hov  = sel ? kAccentHi : kCardHover;
            const ImVec4 act  = sel ? kAccentDk : kCardActive;
            if (SmoothButton(labels[i], base, hov, act, ImVec2(-FLT_MIN, 36)))
                page_ = static_cast<UiPage>(i);
            if (i < 4) ImGui::Dummy(ImVec2(0, 4));
        }

        ImGui::Dummy(ImVec2(0, 10));
        ImGui::Separator();
        ImGui::TextDisabled("v1.0.4");
    }
    ImGui::EndChild();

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
        case UiPage::Play:     draw_play_page(L);     break;
        case UiPage::Versions: draw_versions_page(L); break;
        case UiPage::Fps:      draw_fps_page(L);      break;
        case UiPage::Console:  draw_console_page(L);  break;
        case UiPage::Settings: draw_settings_page(L); break;
    }
    ImGui::EndChild();

    ImGui::End();

    // Idle-CPU gate: only keep polling while something is actually moving
    // (eased hover, smooth scroll, an open popup). render() then blocks on
    // glfwWaitEventsTimeout otherwise — ~0% CPU until the user touches it.
    const bool any_popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup);
    ui_anim_active_ = g_ui_anim || any_popup || ImGui::IsAnyItemActive();
    g_ss.popup_last = any_popup;
}

// ── Page: Play (hero card) ───────────────────────────────────────────────
void Launcher::draw_play_page(const L10n& L) {
    using namespace ui_polish;
    const ImGuiStyle& st = ImGui::GetStyle();
    page_title(L.tab_play.c_str());

    // ── Instance row ─────────────────────────────────────────────────────
    Instance* cur_inst = instance_manager_.get_selected();
    std::string cur_name = cur_inst ? cur_inst->name : "—";
    const float small_btn_w = ImGui::GetFrameHeight() * 1.6f;
    const float inst_reserved = 2.0f * (small_btn_w + st.ItemSpacing.x) + 12.0f;
    ImGui::SetNextItemWidth(control_width("Instance", inst_reserved));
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
    ImVec2 btn_size(small_btn_w, 0);
    ImGui::SameLine();
    if (ImGui::Button("+", btn_size)) {
        std::snprintf(instance_name_buf_, sizeof(instance_name_buf_), "New Instance");
        ImGui::OpenPopup("Create Instance");
    }

    if (ImGui::BeginPopupModal("Create Instance", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Enter a name for the new instance:");
        ImGui::InputText("##inst_name", instance_name_buf_, sizeof(instance_name_buf_));

        std::string new_name(instance_name_buf_);
        bool invalid_chars = (new_name.find_first_of("\\/:*?\"<>|") != std::string::npos || new_name == "." || new_name == "..");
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

        if (ImGui::Button("Create", ImVec2(120, 0))) {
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
        if (ImGui::Button("Cancel", ImVec2(120, 0))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    bool can_delete = (cur_inst != nullptr) && (instance_manager_.all().size() > 1) && !is_working;
    if (!can_delete) ImGui::BeginDisabled();
    if (ImGui::Button("-", btn_size)) ImGui::OpenPopup("Delete Instance");
    if (!can_delete) ImGui::EndDisabled();

    if (ImGui::BeginPopupModal("Delete Instance", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (cur_inst) {
            ImGui::Text("Are you sure you want to delete instance '%s'?", cur_inst->name.c_str());

            static bool permanent_delete = false;
            ImGui::Checkbox("Delete permanently (skip trash)", &permanent_delete);

            if (!permanent_delete) {
                ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "Instance will be moved to ~/.murgi/trash/");
            } else {
                ImGui::TextColored(kError, "WARNING: All mods and saves will be permanently deleted!");
            }

            ImGui::Separator();
            if (ImGui::Button("Yes, Delete", ImVec2(120, 0))) {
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
            if (ImGui::Button("Cancel", ImVec2(120, 0))) {
                permanent_delete = false;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine(0, 12);
    ImGui::Text("Instance");
    ImGui::Dummy(ImVec2(0, 6));

    // ── Hero card: account, version, RAM, PLAY ───────────────────────────
    card_begin("##hero");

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

    ImGui::TextUnformatted(L.account.c_str());
    ImGui::SameLine();
    if (cur_acc == 1) {
        const float act_w = ImGui::CalcTextSize(act_label.c_str()).x + 24.0f;
        ImGui::SetNextItemWidth(std::max(120.0f, ImGui::GetContentRegionAvail().x - act_w - st.ItemSpacing.x));
    } else {
        ImGui::SetNextItemWidth(-FLT_MIN);
    }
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
        ImGui::SameLine();
        const ImVec4& ab = signed_in ? kCard : kAccent;
        const ImVec4& ah = signed_in ? kCardHover : kAccentHi;
        const ImVec4& aa = signed_in ? kCardActive : kAccentDk;
        if (SmoothButton(act_label.c_str(), ab, ah, aa,
                         ImVec2(ImGui::CalcTextSize(act_label.c_str()).x + 24.0f, 0))) {
            if (signed_in) sign_out_microsoft();
            else if (msa_st == 1) cancel_microsoft_sign_in();
            else start_microsoft_sign_in();
        }
    }

    // Microsoft session status (device code / waiting / error).
    if (cur_acc == 1) {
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
    ImGui::SameLine();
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

    // Quick version selector.
    ImGui::TextUnformatted(L.version.c_str());
    ImGui::SameLine();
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
        ImGui::PushStyleColor(ImGuiCol_Button, kAccent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kAccentHi);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, kAccentDk);
        ImGui::Button(L.reload.c_str());
        ImGui::PopStyleColor(3);
        if (ImGui::IsItemClicked()) reload_versions();
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, kError);
        ImGui::TextWrapped("%s", L.versions_failed.c_str());
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L.versions_failed_tip.c_str());
    }

    // Live RAM slider (default 3072 MB).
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

    ImGui::Dummy(ImVec2(0, 6));

    // Status + prominent PLAY button / live progress bar.
    std::string status_line;
    float pr = 0.0f;
    {
        std::lock_guard<std::mutex> lk(status_mutex_);
        status_line = status_text;
        pr = progress;
    }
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
                ImGui::TextUnformatted("  —");
            } else if (eta > 0) {
                int m = eta / 60;
                int s2 = eta % 60;
                char ebuf[64];
                std::snprintf(ebuf, sizeof(ebuf), L.dl_eta_fmt.c_str(), m, s2);
                ImGui::Text("  %s", ebuf);
            }
        }
        ImGui::ProgressBar(pr, ImVec2(-FLT_MIN, 20));
    } else {
        if (!status_line.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s", status_line.c_str());
            ImGui::PopStyleColor();
        }
        if (SmoothButton(L.play.c_str(), kAccent, kAccentHi, kAccentDk,
                         ImVec2(-FLT_MIN, 48))) {
            config_.nickname = nickname_buf_;
            save_settings();
            handle_play_button();
        }
    }
    card_end();
    ImGui::Dummy(ImVec2(0, 4));

    // ── Launch options card: loader, Ultra FPS pack, folders ─────────────
    card_begin("##launch_opts");

    ImGui::TextUnformatted(L.mod_loader.c_str());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);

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

    if (any_loader_ok) {
        const char* loader_label = "Vanilla";
        if (config_.mod_loader == ModLoader::Fabric) loader_label = "Fabric";
        else if (config_.mod_loader == ModLoader::Forge) loader_label = "Forge";
        else if (config_.mod_loader == ModLoader::Quilt) loader_label = "Quilt";
        else if (config_.mod_loader == ModLoader::NeoForge) loader_label = "NeoForge";

        if (ImGui::BeginCombo("##loader_combo", loader_label)) {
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
                    preferred_mod_loader_ = ModLoader::Quilt;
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
    ImGui::Dummy(ImVec2(0, 4));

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
            const auto mods_u8 = mods.u8string();
            const std::string mods_path_utf8(reinterpret_cast<const char*>(mods_u8.data()),
                                             mods_u8.size());
            JavaLauncher::open_url(mods_path_utf8);
        };
        auto open_resource_packs = [&]() {
            fs::path rp = instance_manager_.get_selected()
                              ? instance_manager_.get_selected()->resource_packs_dir()
                              : launcher_paths::minecraft_dir() / "resourcepacks";
            std::error_code ec;
            fs::create_directories(rp, ec);
            const auto rp_u8 = rp.u8string();
            const std::string rp_path_utf8(reinterpret_cast<const char*>(rp_u8.data()),
                                           rp_u8.size());
            JavaLauncher::open_url(rp_path_utf8);
        };

        const bool has_mods_button = (config_.mod_loader == ModLoader::Fabric ||
                                      config_.mod_loader == ModLoader::Forge ||
                                      config_.mod_loader == ModLoader::Quilt ||
                                      config_.mod_loader == ModLoader::NeoForge);
        if (has_mods_button) {
            const float half = row_item_width(2);
            if (SmoothButton(L.my_mods.c_str(), kCard, kCardHover, kCardActive, ImVec2(half, 0)))
                open_mods_dir();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L.my_mods_tip.c_str());
            ImGui::SameLine();
            if (SmoothButton(L.resource_packs.c_str(), kCard, kCardHover, kCardActive, ImVec2(half, 0)))
                open_resource_packs();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L.rp_tip.c_str());
        } else {
            if (SmoothButton(L.resource_packs.c_str(), kCard, kCardHover, kCardActive, ImVec2(-FLT_MIN, 0)))
                open_resource_packs();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L.rp_tip.c_str());
        }
    }
    card_end();
}

// ── Page: Versions & Snapshots browser ───────────────────────────────────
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

void Launcher::draw_versions_page(const L10n& L) {
    using namespace ui_polish;
    page_title(L.tab_versions.c_str());
    if (vb_dirty_) vb_rebuild();

    // Search bar + reload.
    ImGui::SetNextItemWidth(std::max(140.0f, ImGui::GetContentRegionAvail().x - 110.0f));
    ImGui::InputTextWithHint("##vsearch", L.search_versions.c_str(),
                             vb_search_, sizeof(vb_search_));
    ImGui::SameLine();
    if (SmoothButton(L.reload.c_str(), kCard, kCardHover, kCardActive))
        reload_versions();

    // Filter pills.
    const char* pills[5] = {L.filter_all.c_str(), L.filter_releases.c_str(),
                            L.filter_snapshots.c_str(), L.filter_old.c_str(),
                            L.filter_fabric.c_str()};
    for (int i = 0; i < 5; ++i) {
        if (i > 0) ImGui::SameLine();
        const bool sel = (vb_filter_ == i);
        const ImVec4 base = sel ? kAccent   : kCard;
        const ImVec4 hov  = sel ? kAccentHi : kCardHover;
        const ImVec4 act  = sel ? kAccentDk : kCardActive;
        const float w = ImGui::CalcTextSize(pills[i]).x + 26.0f;
        if (SmoothButton(pills[i], base, hov, act, ImVec2(w, 30))) vb_filter_ = i;
    }
    ImGui::Dummy(ImVec2(0, 6));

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

// ── Page: FPS Mods ───────────────────────────────────────────────────────
void Launcher::draw_fps_page(const L10n& L) {
    using namespace ui_polish;
    page_title(L.tab_fps.c_str());

    const bool fabric_ok = version_supports_fabric(config_.selected_version);
    const bool pack_ok = fabric_ok && config_.mod_loader == ModLoader::Fabric &&
                         MinecraftInstaller::supportsPerformanceMods(config_.selected_version);

    card_begin("##fps_pack");
    {
        ImGui::PushStyleColor(ImGuiCol_Text, kText);
        ImGui::TextUnformatted(L.perf_mods.c_str());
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
        const ImGuiStyle& st = ImGui::GetStyle();
        const float col_w = (ImGui::GetContentRegionAvail().x - st.ItemSpacing.x) * 0.5f;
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
            if (SmoothButton(L.my_mods.c_str(), kCard, kCardHover, kCardActive, ImVec2(half, 0))) {
                fs::path mods = instance_manager_.get_selected()
                                    ? instance_manager_.get_selected()->mods_dir()
                                    : launcher_paths::minecraft_dir() / "mods";
                std::error_code ec;
                fs::create_directories(mods, ec);
                const auto u8 = mods.u8string();
                JavaLauncher::open_url(std::string(reinterpret_cast<const char*>(u8.data()), u8.size()));
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L.my_mods_tip.c_str());
            ImGui::SameLine();
            if (SmoothButton(L.resource_packs.c_str(), kCard, kCardHover, kCardActive, ImVec2(half, 0))) {
                fs::path rp = instance_manager_.get_selected()
                                  ? instance_manager_.get_selected()->resource_packs_dir()
                                  : launcher_paths::minecraft_dir() / "resourcepacks";
                std::error_code ec;
                fs::create_directories(rp, ec);
                const auto u8 = rp.u8string();
                JavaLauncher::open_url(std::string(reinterpret_cast<const char*>(u8.data()), u8.size()));
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L.rp_tip.c_str());
        }
    }
    card_end();
}

// ── Page: Console (live launcher + game logs) ────────────────────────────
void Launcher::console_read() {
    console_last_read_ = ImGui::GetTime();
    console_lines_.clear();
    const fs::path p = (console_src_ == 0)
        ? fs::path(logger::log_file_path())
        : launcher_paths::launcher_dir() / "game.log";
    std::ifstream in(p, std::ios::binary);
    if (!in) return;
    in.seekg(0, std::ios::end);
    const std::streamoff sz = in.tellg();
    const std::streamoff take = std::min<std::streamoff>(sz, 128 * 1024);
    if (take <= 0) return;
    in.seekg(sz - take);
    std::string data((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
    in.close();

    std::istringstream ss(data);
    std::string line;
    bool first = true;
    while (std::getline(ss, line)) {
        if (first && take < sz) { first = false; continue; }  // partial head line
        first = false;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        console_lines_.push_back(std::move(line));
    }
    constexpr size_t kMaxLines = 4000;
    if (console_lines_.size() > kMaxLines)
        console_lines_.erase(console_lines_.begin(),
                             console_lines_.begin() +
                                 static_cast<std::ptrdiff_t>(console_lines_.size() - kMaxLines));
}

void Launcher::draw_console_page(const L10n& L) {
    using namespace ui_polish;
    page_title(L.tab_console.c_str());

    const char* srcs[2] = {L.console_src_launcher.c_str(), L.console_src_game.c_str()};
    ImGui::SetNextItemWidth(240);
    if (ImGui::Combo("##console_src", &console_src_, srcs, 2))
        console_last_read_ = -1.0;
    ImGui::SameLine();
    if (SmoothButton(L.console_reload.c_str(), kCard, kCardHover, kCardActive))
        console_last_read_ = -1.0;
    ImGui::SameLine();
    ImGui::Checkbox(L.console_autoscroll.c_str(), &console_autoscroll_);
    ImGui::Dummy(ImVec2(0, 4));

    const double now = ImGui::GetTime();
    if (console_last_read_ < 0.0 || now - console_last_read_ > 0.4)
        console_read();

    ImGui::BeginChild("##console_out", ImVec2(0, 0), ImGuiChildFlags_Borders);
    if (console_lines_.empty()) {
        ImGui::TextDisabled("%s", L.console_empty.c_str());
    } else {
        ImGuiListClipper clip;
        clip.Begin(static_cast<int>(console_lines_.size()));
        while (clip.Step()) {
            for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i)
                ImGui::TextUnformatted(console_lines_[i].c_str());
        }
        if (console_autoscroll_) {
            g_ss.target = ImGui::GetScrollMaxY();
            g_ss.has = true;
        }
    }
    ss_apply(ImGui::GetID("##console_out"));
    ImGui::EndChild();
}

// ── Page: Settings ───────────────────────────────────────────────────────
void Launcher::draw_settings_page(const L10n& L) {
    using namespace ui_polish;
    page_title(L.settings.c_str());

    card_begin("##settings_card");

    ImGui::TextUnformatted(L.language.c_str());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    const char* langs[] = {"English", "Русский"};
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
            if (SmoothButton(L.sign_out.c_str(), kCard, kCardHover, kCardActive))
                sign_out_microsoft();
        } else if (stt == 1) {
            if (!msg.empty()) ImGui::TextWrapped("%s", msg.c_str());
            ImGui::TextDisabled("%s", L.ms_waiting.c_str());
            if (SmoothButton("Cancel", kCard, kCardHover, kCardActive))
                cancel_microsoft_sign_in();
        } else {
            if (stt == 3 && !msg.empty()) {
                char buf[256];
                std::snprintf(buf, sizeof(buf), L.ms_error_fmt.c_str(), msg.c_str());
                ImGui::TextColored(kError, "%s", buf);
            }
            if (SmoothButton(L.sign_in_ms.c_str(), kAccent, kAccentHi, kAccentDk,
                             ImVec2(-FLT_MIN, 0)))
                start_microsoft_sign_in();
        }
    }

    ImGui::Dummy(ImVec2(0, 4));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, 4));

    // Extreme Potato / Max FPS preset (aggressive options.txt + GC threads).
    if (ImGui::Checkbox(L.extreme_potato.c_str(), &extreme_potato_)) save_settings();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L.extreme_tip.c_str());
    ImGui::TextDisabled("%s", L.fps_pack_note.c_str());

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

    hide_window_requested_ = true;

    inst->version_id = launch_version;
    inst->save();
    // Detached launch: the launcher waits only long enough to know the Java
    // process really started, then exits completely — 0 MB of RAM while the
    // game runs. On failure the window comes back with the error.
    bool launched = JavaLauncher::launch(*inst, /*wait_for_exit=*/false,
                                         use_ms_auth ? &auth : nullptr);

    if (launched) {
        LOG_INFO("Minecraft is running — exiting Murgi Launcher to free all RAM");
        should_close_ = true;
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
