#pragma once
#include <string>
#include <vector>
#include <memory>
#include <atomic>
#include <ios>
#include <mutex>
#include <thread>
#include "mod_loader.h"
#include "instance_manager.h"
#include "microsoft_auth.h"
#include "java_launcher.h"

enum class UiLang { En = 0, Ru = 1 };

struct L10n {
    std::string title, language, nickname, version, mod_loader;
    std::string perf_mods, perf_mods_tip;
    std::string mods_need_fabric, mods_need_fabric_tip;
    std::string my_mods, my_mods_tip;
    std::string fabric_not_installed;
    std::string resource_packs, rp_tip;
    std::string memory_alloc, selected_mb_fmt, play;
    std::string ready, preparing, installing_vanilla, installing_fabric_for;
    std::string fabric_installed, install_failed, installing_perf_mods;
    std::string mods_failed, launching, game_launched, launch_failed;
    std::string font_warning;
    std::string invalid_nick_tip;
    std::string versions_failed, versions_failed_tip, reload, loading_versions;
    std::string dl_speed_fmt, dl_eta_fmt, dl_checking;
    std::string settings, close;
    // Account / Microsoft sign-in
    std::string account, account_offline, account_microsoft;
    std::string sign_in_ms, sign_out;
    std::string ms_code_fmt, ms_waiting, ms_signed_in_fmt, ms_error_fmt;
    std::string auth_required, auth_expired;
    // ── Pages & polish (sidebar layout) ──
    std::string tab_play, tab_versions, tab_fps, tab_console;
    std::string search_versions, no_version_results;
    std::string filter_all, filter_releases, filter_snapshots, filter_old, filter_fabric;
    std::string badge_release, badge_snapshot, badge_old;
    std::string console_source, console_src_launcher, console_src_game;
    std::string console_reload, console_autoscroll, console_empty;
    std::string extreme_potato, extreme_tip;
    std::string fps_pack_note, ms_manage;
};

// Second string table (Millida/Ore-UI overhaul): kept separate so the
// original L10n aggregates stay untouched.
struct L10nB {
    // Tabs
    std::string tab_instances, tab_wardrobe;
    // Play hero section headers
    std::string hero_account, hero_instance;
    // Instances page
    std::string inst_select, inst_duplicate, inst_repair, inst_open;
    std::string inst_repairing, inst_repair_done, inst_dup_done, inst_none;
    std::string inst_active;
    // Versions page
    std::string loader_label;
    // FPS & Mods page
    std::string fps_boost, mods_title, mods_none;
    std::string rp_title, rp_none;
    // Wardrobe page
    std::string skin_title, skin_load, skin_reset, skin_open;
    std::string skin_hint, skin_loaded, skin_bad;
    // Console page
    std::string copy_log, clear_log, log_copied;
    // Settings page
    std::string java_path, java_path_hint, java_reset;
    std::string jvm_flags, jvm_flags_hint;
    std::string ui_sounds, ui_volume;
    std::string exit_on_launch, exit_on_launch_hint;
    // Customize & Accessibility page
    std::string tab_customize;
    std::string bg_title, bg_live, bg_pick, bg_import, bg_none, bg_proc, bg_dim, bg_card;
    std::string accent_title, preset_emerald, preset_crimson, preset_cyan, preset_purple, preset_stone;
    std::string typo_title, font_label, font_modern, font_pixel, ui_scale, high_contrast, reduce_motion;
    // Window controls (top-right header bar + Settings tab)
    std::string fullscreen_on, fullscreen_off;
};

// Left-sidebar pages of the launcher window.
enum class UiPage { Play = 0, Instances, Versions, Fps, Wardrobe, Console, Customize, Settings };

class Launcher {
public:
    struct Config {
        std::string nickname = "Steve";
        std::string selected_version;
        int memory_mb = 3072;                 // 3 GB — default for low-spec PCs
        ModLoader mod_loader = ModLoader::Vanilla;
        int account_type = 0;                 // 0 = offline/local (default), 1 = Microsoft
        bool extreme_potato = false;          // Extreme Potato / Max FPS preset
        bool exit_on_launch = true;           // exit fully when the game starts (0 MB)
        std::string java_path;                // global Java override (instance wins if set)
        std::string jvm_flags;                // editable base JVM flags (G1GC profile)
    };

    Launcher();
    ~Launcher();

    void init();
    void render();
    bool should_close() const;

    Config& get_config() { return config_; }
    const std::vector<std::string>& get_versions() const { return release_versions_; }



    void set_status(const std::string& text, float new_progress);

    // Скорость и ETA текущей стадии. ETA < 0 — неизвестно.
    double download_speed_mbps() const;
    int download_eta_seconds() const;
    bool download_checking() const;


    UiLang ui_lang() const { return lang_; }

    // Перезагрузить список версий (кнопка Reload при пустом списке).
    void reload_versions();

private:
    Config config_;
    InstanceManager instance_manager_;
    char instance_name_buf_[64] = "New Instance";
    std::vector<std::string> release_versions_;
    int memory_index_ = 3;                    // 3072 MB by default
    std::atomic<bool> should_close_{false};
    std::atomic<bool> hide_window_requested_{false};
    std::atomic<bool> show_window_requested_{false};
    std::atomic<bool> iconify_window_requested_{false};

    // Windowed ↔ borderless fullscreen (F11 / header + Settings buttons).
    bool fullscreen_ = false;              // true while on glfwSetWindowMonitor
    bool f11_down_ = false;                // F11 edge detector (render loop)
    int win_restore_x_ = 100, win_restore_y_ = 100;   // windowed geometry
    int win_restore_w_ = 900, win_restore_h_ = 600;   // saved before switching


    std::atomic<bool> is_working{false};
    std::string status_text;
    float progress = 0.0f;
    std::mutex status_mutex_;

    std::thread worker_;
    std::thread reload_thread_;


    std::atomic<UiLang> lang_{UiLang::En};
    const L10n& tr() const;


    bool load_settings();
    void save_settings() const;


    bool ultra_fps_checked_ = true;
    bool extreme_potato_ = false;             // Settings toggle (Extreme Potato / Max FPS)
    ModLoader preferred_mod_loader_ = ModLoader::Vanilla;

    // ── UI pages / polish ───────────────────────────────────────────────
    UiPage page_ = UiPage::Play;
    bool ui_anim_active_ = false;            // an eased animation is still settling (idle-CPU gate)
    std::string font_path_;                  // chosen UI font (rebuilt on DPI change)
    float font_scale_ = 1.0f;                // content scale the font was built at

    // Versions & Snapshots browser
    struct VbEntry { std::string id; int type; };  // type: 0 release, 1 snapshot, 2 old beta/alpha
    std::vector<VbEntry> vb_list_;
    bool vb_dirty_ = true;
    char vb_search_[64] = {};
    int vb_filter_ = 0;                      // 0 All, 1 Releases, 2 Snapshots, 3 Old, 4 Fabric

    // Live console (tails launcher log / game.log)
    std::vector<std::string> console_lines_;
    int console_src_ = 0;                    // 0 = launcher log, 1 = game output
    double console_last_read_ = -1.0;
    bool console_autoscroll_ = true;
    std::streamoff console_mark_[2] = {0, 0}; // Clear() byte marks per source

    // ── Millida / Ore-UI overhaul state ────────────────────────────────
    const L10nB& tr2() const;                // second string table (en/ru)
    bool ui_sounds_on_ = true;
    float ui_volume_ = 0.7f;
    bool exit_on_launch_ = true;
    // ── Live .mp4 wallpaper (backgrounds/ next to CreatorSS.exe) ─────────
    bool wallpaper_on_ = true;               // "Live Wallpaper: ON/OFF"
    std::string wallpaper_file_;             // "" → procedural shader-meadow
    float wall_dim_ = 0.35f;                 // Background Dimming 0 .. 0.9
    std::vector<std::string> bg_files_;      // cached *.mp4 list for the picker
    bool bg_files_dirty_ = true;
    // ── Customize & Accessibility ────────────────────────────────────────
    float accent_f_[3] = {0.8824f, 0.1137f, 0.2824f};  // live accent (#E11D48)
    float ui_scale_ = 1.0f;                 // FontScaleMain 0.85 .. 1.30
    int font_style_ = 0;                    // 0 Modern Geometric / 1 Pixel
    bool font_rebuild_requested_ = false;   // atlas swap applied between frames
    bool high_contrast_ = false;
    bool reduce_motion_ = false;
    float card_opacity_ = 0.76f;            // frosted card ChildBg alpha 0.55 .. 1.0
    char java_path_buf_[512] = "";
    std::string jvm_flags_;                  // editable base JVM flags
    char jvm_flags_buf_[1024] = "";
    // Installed mods / resource packs cache for the FPS & Mods page
    struct PackFile { std::string filename; std::string title; bool enabled; };
    std::vector<PackFile> installed_mods_;
    std::vector<PackFile> resource_packs_;
    bool pack_files_dirty_ = true;
    // Skin (Wardrobe)
    unsigned int skin_tex_ = 0;              // GL texture id (created lazily)
    bool skin_custom_ = false;               // true when skin.png is loaded
    bool skin_tex_dirty_ = true;
    // Repair / watcher threads
    std::thread aux_thread_;                 // instance Repair Files
    std::thread watcher_;                    // restore window when game exits
    void start_game_watcher();


    int invalid_nick_drops_ = 0;


    char nickname_buf_[32] = "Steve";

    struct GLFWwindow* window_ = nullptr;
    unsigned int clear_color_ = 0x161312;    // theme background #121316 (r|(g<<8)|(b<<16))

    // Флаг Reload: чтобы не подвисал UI, версии докачиваются в фоновом потоке.
    // Результат переносится в release_versions_ только в render() (главный поток).
    std::atomic<bool> reload_requested_{false};
    std::atomic<bool> reload_ready_{false};
    std::atomic<bool> versions_reload_failed_{false};
    std::vector<std::string> versions_pending_;

    // ── Microsoft account (device-code sign-in) ─────────────────────────────
    // msa_state_: 0 = idle, 1 = waiting for browser approval,
    //             2 = signed in, 3 = failed (see msa_message_).
    std::atomic<int> msa_state_{0};
    std::atomic<bool> msa_cancel_{false};
    std::string msa_message_;                 // guarded by msa_mutex_
    mutable std::mutex msa_mutex_;
    mutable std::mutex settings_mutex_;       // serializes save_settings() across threads
    std::thread msa_thread_;
    msa::Session ms_session_;                 // guarded by msa_mutex_
    bool ms_signed_in_ = false;               // guarded by msa_mutex_

    void start_microsoft_sign_in();
    void cancel_microsoft_sign_in();
    void sign_out_microsoft();
    // Готовит auth для запуска; false + msg = нельзя запускать.
    bool prepare_launch_auth(JavaLauncher::AuthInfo& auth, std::string& msg);

    void setup_imgui(float dpi_scale);
    void rebuild_font(float dpi_scale);
    void handle_content_scale(float sx, float sy);
    void toggle_fullscreen();
    void draw_ui();
    void draw_play_page(const L10n& L, const L10nB& B);
    void draw_instances_page(const L10n& L, const L10nB& B);
    void draw_versions_page(const L10n& L, const L10nB& B);
    void draw_fps_page(const L10n& L, const L10nB& B);
    void draw_wardrobe_page(const L10n& L, const L10nB& B);
    void draw_console_page(const L10n& L, const L10nB& B);
    void draw_settings_page(const L10n& L, const L10nB& B);
    void draw_customize_page(const L10n& L, const L10nB& B);
    void vb_rebuild();
    void console_read();
    void console_read_from(int src);
    void refresh_pack_files();
    void ensure_skin_texture();
    void load_skin_from(const std::string& path, bool custom);
    void repair_instance(Instance* inst);
    void handle_play_button();
    void play_worker(Config cfg, bool install_mods, const L10n& L);
};
