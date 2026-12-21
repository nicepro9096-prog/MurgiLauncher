#pragma once
#include <atomic>
#include <cstddef>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace MinecraftInstaller
{
    using ProgressFn = void (*)(size_t bytes_done, size_t bytes_total,
                                const char* stage, void* user);
    void set_progress_callback(ProgressFn fn, void* user);
    extern std::atomic<bool> g_cancel_requested;
    void request_cancel();
    bool is_cancelled();

    // Пишет поток загрузки, читает UI. ETA -1 = неизвестно.
    extern std::atomic<double> g_download_speed_mbps;
    extern std::atomic<int> g_download_eta_seconds;
    extern std::atomic<bool> g_download_checking;

    // Процент 0..100 внутри окна текущей стадии (libraries 10..45 и т.п.).
    int bar_percent(size_t bytes_done, size_t bytes_total);

    bool install(const std::string& version);
    std::string installFabric(const std::string& version);
    std::string installForge(const std::string& mc_version);
    std::string installQuilt(const std::string& mc_version);
    std::string installNeoForge(const std::string& mc_version);

    // Причина последнего сбоя install / installFabric. Пусто, если её не было.
    std::string last_error();

    bool installPerformanceMods(const std::filesystem::path& game_dir,
                                const std::string& mc_version,
                                bool extreme_potato = false);

    // Applies the Ultra FPS options.txt profile directly (no mods). Used
    // when Extreme Potato is on but the pack itself isn't being installed.
    void apply_fps_options(const std::filesystem::path& game_dir,
                           bool extreme_potato);

    // Ultra FPS pack (Fabric API, Sodium, Lithium, FerriteCore,
    // ImmediatelyFast, Entity Culling, ModernFix, BadOptimizations,
    // More Culling, Noisium, Dynamic FPS — fetched from Modrinth; a mod
    // without a build for the target version is skipped) exists only for
    // Minecraft 1.16.4+. Below that version nothing is shown or installed.
    bool supportsPerformanceMods(const std::string& mc_version);
    std::string findFabricDir(const std::string& mc_version);
}
