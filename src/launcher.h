#pragma once
#include <string>
#include <vector>
#include <memory>
#include <atomic>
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
};

class Launcher {
public:
    struct Config {
        std::string nickname = "Steve";
        std::string selected_version;
        int memory_mb = 3072;                 // 3 GB — default for low-spec PCs
        ModLoader mod_loader = ModLoader::Vanilla;
        int account_type = 0;                 // 0 = offline/local (default), 1 = Microsoft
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
    ModLoader preferred_mod_loader_ = ModLoader::Vanilla;


    int invalid_nick_drops_ = 0;


    char nickname_buf_[32] = "Steve";

    struct GLFWwindow* window_ = nullptr;
    unsigned int clear_color_ = 0x1e1e2e;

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

    void setup_imgui();
    void draw_ui();
    void handle_play_button();
    void play_worker(Config cfg, bool install_mods, const L10n& L);
};
