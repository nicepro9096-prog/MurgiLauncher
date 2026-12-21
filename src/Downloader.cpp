#include "MinecraftInstaller.h"
#include "curl_tls.h"
#include "logger.h"
#include "Downloader.h"
#include "paths.h"

#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace MinecraftInstaller {
    std::atomic<double> g_download_speed_mbps{0.0};
    std::atomic<int> g_download_eta_seconds{-1};
    std::atomic<bool> g_download_checking{false};
}

namespace downloader {
    std::string g_stage_label;
    MinecraftInstaller::ProgressFn g_progress_fn = nullptr;
    void* g_progress_user = nullptr;
    std::string g_last_error;

    void set_install_error(const std::string& msg) {
        g_last_error = msg;
        LOG_ERROR(msg);
    }

    std::atomic<size_t> g_bytes_done{0};
    std::atomic<int> g_verify_inflight{0};
    int g_stage_pct_from = -1;
    int g_stage_pct_to = -1;

    std::chrono::steady_clock::time_point g_stage_start_time = std::chrono::steady_clock::now();
    size_t g_stage_bytes_at_start = 0;

    constexpr double kSpeedWarmupSec = 3.0;
    constexpr double kMinEtaSpeedMbps = 0.02;
    constexpr int kMaxEtaSec = 86400;

    thread_local bool t_count_bytes = false;
    thread_local size_t t_attempt_bytes = 0;
    thread_local bool t_write_error = false;

    void report_progress(int pct, const char* stage) {
        if (!g_progress_fn) return;
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        g_progress_fn(static_cast<size_t>(pct), 0, stage, g_progress_user);
    }

    void reset_speed_state() {
        g_stage_start_time = std::chrono::steady_clock::now();
        g_stage_bytes_at_start = 0;
        g_bytes_done.store(0, std::memory_order_relaxed);
        g_verify_inflight.store(0, std::memory_order_relaxed);
        g_stage_pct_from = -1;
        g_stage_pct_to = -1;
        MinecraftInstaller::g_download_speed_mbps.store(0.0, std::memory_order_relaxed);
        MinecraftInstaller::g_download_eta_seconds.store(-1, std::memory_order_relaxed);
        MinecraftInstaller::g_download_checking.store(false, std::memory_order_relaxed);
    }

    void update_speed_eta(size_t bytes_done, size_t bytes_total) {
        if (bytes_total == 0) return;
        if (bytes_done > bytes_total) bytes_done = bytes_total;
        bool hashing = g_verify_inflight.load(std::memory_order_relaxed) > 0;
        if (hashing) {
            MinecraftInstaller::g_download_checking.store(true, std::memory_order_relaxed);
            return;
        }
        MinecraftInstaller::g_download_checking.store(false, std::memory_order_relaxed);
        double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_stage_start_time).count();
        if (elapsed < kSpeedWarmupSec) {
            MinecraftInstaller::g_download_speed_mbps.store(0.0, std::memory_order_relaxed);
            MinecraftInstaller::g_download_eta_seconds.store(-1, std::memory_order_relaxed);
            return;
        }
        size_t transferred = (bytes_done >= g_stage_bytes_at_start) ? (bytes_done - g_stage_bytes_at_start) : 0;
        double speed_mbps = (static_cast<double>(transferred) / 1024.0 / 1024.0) / elapsed;
        MinecraftInstaller::g_download_speed_mbps.store(speed_mbps, std::memory_order_relaxed);
        size_t remaining = bytes_total - bytes_done;
        if (remaining < 1024 * 1024) {
            MinecraftInstaller::g_download_eta_seconds.store(1, std::memory_order_relaxed);
            return;
        }
        if (speed_mbps < kMinEtaSpeedMbps) {
            MinecraftInstaller::g_download_eta_seconds.store(-1, std::memory_order_relaxed);
            return;
        }
        double speed_bps = speed_mbps * 1024.0 * 1024.0;
        double eta_d = static_cast<double>(remaining) / speed_bps;
        int eta = -1;
        if (eta_d > 0.0 && eta_d <= static_cast<double>(kMaxEtaSec))
            eta = static_cast<int>(std::ceil(eta_d));
        MinecraftInstaller::g_download_eta_seconds.store(eta, std::memory_order_relaxed);
    }

    // === ВОЗВРАЩЕНЫ ПРОПАВШИЕ ФУНКЦИИ ===
    bool is_version_less(const std::string& version, int target_major, int target_minor, int target_patch) {
        int major = 0, minor = 0, patch = 0;
        std::sscanf(version.c_str(), "%d.%d.%d", &major, &minor, &patch);
        if (major != target_major) return major < target_major;
        if (minor != target_minor) return minor < target_minor;
        return patch < target_patch;
    }

    bool version_complete(const fs::path& dir) {
        std::error_code ec;
        return fs::is_regular_file(dir / ".complete", ec);
    }

    void mark_version_complete(const fs::path& dir) {
        std::ofstream(dir / ".complete", std::ios::binary).put('\n');
    }
    // ====================================

    std::once_flag curl_global_once;
    void ensure_curl_global() { std::call_once(curl_global_once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); }); }
    bool apply_tls(CURL* curl) { ensure_curl_global(); return curl_tls::apply(curl); }

    std::string log_curl_failure(const std::string& url, CURLcode rc, int attempt = 0) {
        std::ostringstream ss;
        ss << "Download failed";
        if (attempt) ss << " (attempt " << attempt << ")";
        ss << " [" << (g_stage_label.empty() ? "down" : g_stage_label.c_str()) << "] "
           << curl_easy_strerror(rc) << ": " << url;
        std::string msg = ss.str();
        LOG_ERROR(msg);
        return msg;
    }

    size_t write_file(void* ptr, size_t size, size_t count, FILE* file) {
        size_t n = fwrite(ptr, size, count, file);
        if (n != count) t_write_error = true;
        size_t nbytes = n * size;
        if (t_count_bytes && nbytes > 0) {
            t_attempt_bytes += nbytes;
            g_bytes_done.fetch_add(nbytes, std::memory_order_relaxed);
        }
        return nbytes;
    }

    static FILE* open_write_binary(const fs::path& path) {
#ifdef _WIN32
        return _wfopen(path.c_str(), L"wb");
#else
        return fopen(path.c_str(), "wb");
#endif
    }

    bool download(const std::string& url, const fs::path& path) {
        ensure_curl_global();
        fs::create_directories(path.parent_path());
        std::string last_fail;
        for (int attempt = 1; attempt <= 2; ++attempt) {
            CURL* curl = curl_easy_init();
            if (!curl) { set_install_error("Failed to initialize curl"); return false; }
            apply_tls(curl);
            FILE* file = open_write_binary(path);
            if (!file) { curl_easy_cleanup(curl); set_install_error("Failed to open " + path.string()); return false; }
            curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
            curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(curl, CURLOPT_USERAGENT, "CreatorSS/1.1.0");
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_file);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, file);
            curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
            t_write_error = false;
            CURLcode result = curl_easy_perform(curl);
            if (t_write_error) result = CURLE_WRITE_ERROR;
            t_write_error = false;
            fclose(file);
            curl_easy_cleanup(curl);
            if (result == CURLE_OK) return true;
            fs::remove(path);
            last_fail = log_curl_failure(url, result, attempt);
        }
        if (last_fail.empty()) last_fail = "Download failed: " + url;
        g_last_error = last_fail;
        return false;
    }

    static size_t write_string_callback(void* ptr, size_t size, size_t nmemb, void* userdata) {
        std::string* str = static_cast<std::string*>(userdata);
        str->append(static_cast<char*>(ptr), size * nmemb);
        return size * nmemb;
    }

    json download_json(const std::string& url) {
        ensure_curl_global();
        CURL* curl = curl_easy_init();
        if (!curl) throw std::runtime_error("Failed to initialize curl");
        apply_tls(curl);
        std::string data;
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "CreatorSS/1.1.0");
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_string_callback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &data);
        CURLcode result = curl_easy_perform(curl);
        long http_code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
        curl_easy_cleanup(curl);
        if (result != CURLE_OK) {
            LOG_ERROR("Failed to download JSON: " << curl_easy_strerror(result) << " (HTTP code: " << http_code << ") URL: " << url);
            throw std::runtime_error(std::string("Failed to download JSON: ") + curl_easy_strerror(result) + " (HTTP code: " + std::to_string(http_code) + ")");
        }
        if (data.empty()) throw std::runtime_error("Downloaded JSON is empty");
        return json::parse(data);
    }

    bool sha1_of_file(const fs::path& path, std::string& out_hex) {
#ifdef _WIN32
        FILE* file = _wfopen(path.c_str(), L"rb");
#else
        FILE* file = fopen(path.c_str(), "rb");
#endif
        if (!file) return false;
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
        if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha1(), nullptr) != 1) { fclose(file); return false; }
        unsigned char buf[8192];
        size_t nread = 0;
        while ((nread = fread(buf, 1, sizeof(buf), file)) > 0) {
            if (EVP_DigestUpdate(ctx.get(), buf, nread) != 1) { fclose(file); return false; }
        }
        if (ferror(file)) { fclose(file); return false; }
        fclose(file);
        unsigned char md[EVP_MAX_MD_SIZE];
        unsigned int md_len = 0;
        if (EVP_DigestFinal_ex(ctx.get(), md, &md_len) != 1) return false;
        static constexpr char hexdigits[] = "0123456789abcdef";
        out_hex.resize(static_cast<size_t>(md_len) * 2);
        for (unsigned int i = 0; i < md_len; ++i) {
            out_hex[i * 2] = hexdigits[(md[i] >> 4) & 0x0F];
            out_hex[i * 2 + 1] = hexdigits[md[i] & 0x0F];
        }
        return true;
    }

    std::string to_lower(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return s;
    }

    bool verify_sha1(const fs::path& path, const std::string& expected) {
        if (expected.empty()) return true;
        std::string actual;
        if (!sha1_of_file(path, actual)) return false;
        return actual == to_lower(expected);
    }

    size_t json_file_size(const json& j) {
        if (!j.contains("size") || !j["size"].is_number_integer()) return 0;
        try {
            int64_t sz = j["size"].get<int64_t>();
            if (sz <= 0) return 0;
            return static_cast<size_t>(sz);
        } catch (...) { return 0; }
    }

    bool download_item(CURL* curl, const DownloadItem& it) {
        t_count_bytes = false;
        t_attempt_bytes = 0;
        try {
            fs::create_directories(it.dest.parent_path());
            fs::path tmp = it.dest; tmp += ".part";
            FILE* file = open_write_binary(tmp);
            if (!file) return false;
            curl_easy_reset(curl);
            apply_tls(curl);
            curl_easy_setopt(curl, CURLOPT_URL, it.url.c_str());
            curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(curl, CURLOPT_USERAGENT, "CreatorSS/1.1.0");
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_file);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, file);
            curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
            curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
            curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 45L);
            t_count_bytes = it.size > 0;
            t_write_error = false;
            CURLcode result = curl_easy_perform(curl);
            if (t_write_error) result = CURLE_WRITE_ERROR;
            t_write_error = false;
            t_count_bytes = false;
            fclose(file);
            bool ok = (result == CURLE_OK);
            if (!ok) log_curl_failure(it.url, result);
            if (ok && !it.sha1.empty()) {
                g_verify_inflight.fetch_add(1, std::memory_order_relaxed);
                ok = verify_sha1(tmp, it.sha1);
                g_verify_inflight.fetch_sub(1, std::memory_order_relaxed);
            }
            if (ok) {
#ifdef _WIN32
                ok = MoveFileExW(tmp.c_str(), it.dest.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
                std::error_code ec; fs::rename(tmp, it.dest, ec); ok = !ec;
#endif
            }
            if (!ok) {
                std::error_code ec; fs::remove(tmp, ec);
                if (t_attempt_bytes != 0) { g_bytes_done.fetch_sub(t_attempt_bytes, std::memory_order_relaxed); t_attempt_bytes = 0; }
            }
            return ok;
        } catch (...) {
            t_count_bytes = false;
            if (t_attempt_bytes != 0) { g_bytes_done.fetch_sub(t_attempt_bytes, std::memory_order_relaxed); t_attempt_bytes = 0; }
            return false;
        }
    }

    bool download_item_once(const DownloadItem& it) {
        ensure_curl_global();
        CURL* curl = curl_easy_init();
        if (!curl) return false;
        bool ok = download_item(curl, it);
        curl_easy_cleanup(curl);
        return ok;
    }

    bool parallel_download(std::vector<DownloadItem> items, const std::string& stage_label, unsigned max_workers, int pct_from, int pct_to) {
        if (MinecraftInstaller::is_cancelled()) { set_install_error("Cancelled by user"); return false; }
        if (items.empty()) return true;
        ensure_curl_global();
        std::vector<DownloadItem> todo;
        std::vector<DownloadItem> to_verify;
        todo.reserve(items.size());
        for (auto& it : items) {
            if (MinecraftInstaller::is_cancelled()) { set_install_error("Cancelled by user"); return false; }
            if (!fs::exists(it.dest)) { todo.push_back(std::move(it)); continue; }
            if (it.size > 0) {
                // Fast path: same size as the manifest entry → treat as cached,
                // no hashing (this covers libraries and assets).
                std::error_code ec;
                const bool same_size = (fs::file_size(it.dest, ec) == it.size) && !ec;
                if (!same_size) todo.push_back(std::move(it));
            } else if (it.sha1.empty()) {
                // Nothing to check — already on disk.
            } else {
                to_verify.push_back(std::move(it));
            }
        }

        // [CreatorSS] Parallel verification: cached files that only have a SHA1
        // (no size to cheaply compare) are hashed across a thread pool
        // instead of one-by-one on the main thread. Corrupt ones re-download.
        if (!to_verify.empty()) {
            if (MinecraftInstaller::is_cancelled()) { set_install_error("Cancelled by user"); return false; }
            MinecraftInstaller::g_download_checking.store(true, std::memory_order_relaxed);
            LOG_INFO(stage_label << ": verifying " << to_verify.size()
                                 << " cached file(s) in parallel");
            std::atomic<size_t> vnext(0);
            std::mutex vfail_mtx;
            std::vector<DownloadItem> corrupted;
            unsigned vhw = std::thread::hardware_concurrency();
            if (vhw == 0) vhw = 4;
            const unsigned vworkers =
                std::max(1u, std::min<unsigned>(vhw, static_cast<unsigned>(to_verify.size())));
            std::vector<std::thread> vpool;
            vpool.reserve(vworkers);
            for (unsigned w = 0; w < vworkers; ++w) {
                vpool.emplace_back([&] {
                    for (;;) {
                        const size_t i = vnext.fetch_add(1);
                        if (i >= to_verify.size()) break;
                        if (MinecraftInstaller::is_cancelled()) break;
                        const DownloadItem& it = to_verify[i];
                        if (!verify_sha1(it.dest, it.sha1)) {
                            std::lock_guard<std::mutex> lk(vfail_mtx);
                            corrupted.push_back(it);
                        }
                    }
                });
            }
            for (auto& t : vpool) t.join();
            MinecraftInstaller::g_download_checking.store(false, std::memory_order_relaxed);
            if (MinecraftInstaller::is_cancelled()) { set_install_error("Cancelled by user"); return false; }
            for (auto& it : corrupted) {
                LOG_WARN("Checksum mismatch for cached file, re-downloading: "
                         << (it.label.empty() ? it.dest.string() : it.label));
                todo.push_back(std::move(it));
            }
        }
        if (todo.empty()) return true;

        const size_t total = todo.size();
        unsigned hw = std::thread::hardware_concurrency();
        if (hw == 0) hw = 4;
        unsigned by_cpu = hw * 4;
        unsigned by_files = 16;
        if (total <= 10) by_files = 4;
        else if (total <= 100) by_files = 8;
        unsigned workers = std::min(by_cpu, by_files);
        workers = std::min(workers, max_workers);
        if (const char* env = std::getenv("LAUNCHER_DL_THREADS")) {
            long n = std::strtol(env, nullptr, 10);
            if (n >= 1 && n <= 64) workers = static_cast<unsigned>(n);
        }
        if (workers > total) workers = static_cast<unsigned>(total);
        g_stage_label = stage_label;
        LOG_INFO(stage_label << ": " << total << " files to download, " << workers << " threads");

        size_t bytes_total = 0;
        for (const auto& it : todo) if (it.size > 0) bytes_total += it.size;
        reset_speed_state();
        g_stage_pct_from = pct_from;
        g_stage_pct_to = pct_to;

        std::atomic<size_t> next(0), done(0);
        std::atomic<int> workers_alive(workers);
        std::mutex fail_mtx;
        std::vector<DownloadItem> failed;

        auto worker = [&] {
            CURL* curl = curl_easy_init();
            if (!curl) { workers_alive.fetch_sub(1); return; }
            for (;;) {
                if (MinecraftInstaller::is_cancelled()) break;
                size_t i = next.fetch_add(1);
                if (i >= total) break;
                const DownloadItem& it = todo[i];
                bool ok = download_item(curl, it);
                if (!ok && !MinecraftInstaller::is_cancelled()) ok = download_item(curl, it);
                if (!ok && !MinecraftInstaller::is_cancelled()) {
                    std::lock_guard<std::mutex> lk(fail_mtx);
                    failed.push_back(it);
                }
                done.fetch_add(1);
            }
            curl_easy_cleanup(curl);
            workers_alive.fetch_sub(1);
        };

        std::vector<std::thread> pool;
        pool.reserve(workers);
        for (unsigned w = 0; w < workers; ++w) pool.emplace_back(worker);

        auto pct_now = [&](size_t files_done) -> int {
            double frac = 0.0;
            if (bytes_total > 0) {
                size_t bytes_done = g_bytes_done.load(std::memory_order_relaxed);
                if (bytes_done > bytes_total) bytes_done = bytes_total;
                frac = static_cast<double>(bytes_done) / static_cast<double>(bytes_total);
            } else if (total > 0) {
                frac = static_cast<double>(files_done) / static_cast<double>(total);
            }
            if (pct_from < 0 || pct_to <= pct_from) return static_cast<int>(100.0 * frac);
            return pct_from + static_cast<int>((pct_to - pct_from) * frac);
        };
        auto publish = [&](size_t d) {
            if (bytes_total == 0) { report_progress(pct_now(d), stage_label.c_str()); return; }
            size_t bytes_done = g_bytes_done.load(std::memory_order_relaxed);
            if (bytes_done > bytes_total) bytes_done = bytes_total;
            update_speed_eta(bytes_done, bytes_total);
            if (!g_progress_fn) return;
            g_progress_fn(bytes_done, bytes_total, stage_label.c_str(), g_progress_user);
        };
        bool ok = true;
        while (done.load(std::memory_order_relaxed) < total) {
            if (MinecraftInstaller::is_cancelled()) { set_install_error("Cancelled by user"); ok = false; break; }
            if (workers_alive.load() == 0 && done.load() < total) { set_install_error("Download failed: all workers exited"); ok = false; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            size_t d = done.load(std::memory_order_relaxed);
            publish(d);
        }
        for (auto& t : pool) t.join();
        if (!MinecraftInstaller::is_cancelled()) publish(total);

        if (MinecraftInstaller::is_cancelled()) { set_install_error("Cancelled by user"); ok = false; }
        if (!MinecraftInstaller::is_cancelled() && !failed.empty()) {
            LOG_WARN(stage_label << ": " << failed.size() << " file(s) failed in pool, retrying one by one...");
            std::vector<DownloadItem> still_failed;
            for (const auto& it : failed) {
                if (MinecraftInstaller::is_cancelled()) { set_install_error("Cancelled by user"); ok = false; break; }
                if (!download_item_once(it)) still_failed.push_back(it);
                if (!MinecraftInstaller::is_cancelled()) publish(total);
            }
            if (!still_failed.empty()) {
                const auto& first = still_failed.front();
                std::string msg = "Failed to download: " + first.url;
                if (!first.label.empty()) msg += " (" + first.label + ")";
                if (still_failed.size() > 1) msg += " and " + std::to_string(still_failed.size() - 1) + " more";
                g_last_error = msg;
                for (const auto& it : still_failed) LOG_ERROR("Failed to download: " << it.url << (it.label.empty() ? "" : " (" + it.label + ")"));
                ok = false;
            }
        }
        if (MinecraftInstaller::is_cancelled()) { set_install_error("Cancelled by user"); ok = false; }
        reset_speed_state();
        return ok;
    }

    bool library_allowed(const json& lib) {
        if (!lib.contains("rules") || !lib["rules"].is_array()) return true;
        bool allowed = false;
        for (const auto& rule : lib["rules"]) {
            if (!rule.contains("action")) continue;
            bool os_match = true;
            if (rule.contains("os") && rule["os"].contains("name")) {
#if defined(_WIN32)
                os_match = (rule["os"]["name"].get<std::string>() == "windows");
#elif defined(__APPLE__)
                os_match = (rule["os"]["name"].get<std::string>() == "osx");
#else
                os_match = (rule["os"]["name"].get<std::string>() == "linux");
#endif
            }
            if (os_match) allowed = (rule["action"].get<std::string>() == "allow");
        }
        return allowed;
    }

    bool ensure_libraries(const fs::path& version_dir, const json& metadata, int pct_from, int pct_to) {
        if (!metadata.contains("libraries")) { set_install_error("Metadata has no libraries section"); return false; }
        std::vector<DownloadItem> items;
        for (const auto& library : metadata["libraries"]) {
            if (!library_allowed(library)) continue;
            if (!library.contains("downloads") || !library["downloads"].contains("artifact")) continue;
            auto artifact = library["downloads"]["artifact"];
            std::string url = artifact.value("url", std::string());
            if (url.empty()) continue;
            DownloadItem it;
            it.url = url;
            it.dest = version_dir / "libraries" / artifact["path"].get<std::string>();
            it.sha1 = artifact.value("sha1", std::string());
            it.label = artifact["path"].get<std::string>();
            it.size = json_file_size(artifact);
            items.push_back(std::move(it));
        }
        return parallel_download(std::move(items), "Libraries", 16, pct_from, pct_to);
    }

    bool ensure_assets(const fs::path& minecraft, const json& metadata, int pct_from, int pct_to) {
        if (!metadata.contains("assetIndex")) return true;
        const auto& ai = metadata["assetIndex"];
        std::string asset_index_url = ai["url"];
        std::string asset_index_id = ai["id"];
        std::string index_sha = ai.value("sha1", std::string());
        fs::path assets = minecraft / "assets";
        fs::path index_file = assets / "indexes" / (asset_index_id + ".json");
        bool index_ok = fs::exists(index_file) && (index_sha.empty() || verify_sha1(index_file, index_sha));
        if (!index_ok) {
            LOG_INFO("Downloading asset index...");
            if (!download(asset_index_url, index_file)) return false;
            if (!index_sha.empty() && !verify_sha1(index_file, index_sha)) { set_install_error("SHA1 mismatch: asset index " + asset_index_id); return false; }
        }

        // [CreatorSS] Skip redundant asset checks: once a full pass verified this
        // exact index, a marker file lets later launches skip re-reading the
        // index and re-stat'ing thousands of cached objects entirely.
        // The marker is only written after a fully successful pass and is
        // invalidated automatically when the index SHA1 changes.
        fs::path ok_marker = assets / "indexes" / (asset_index_id + ".json.verified");
        if (fs::exists(ok_marker)) {
            std::string marker_sha;
            std::ifstream mf(ok_marker);
            std::getline(mf, marker_sha);
            if (index_sha.empty() || marker_sha == index_sha) {
                LOG_INFO("Assets for index '" << asset_index_id
                         << "' already verified — skipping checks");
                report_progress(100, "Assets");
                return true;
            }
        }

        json asset_index;
        try {
            std::ifstream file(index_file);
            if (!file) { set_install_error("Failed to open asset index"); return false; }
            file >> asset_index;
        } catch (const std::exception& e) { set_install_error(std::string("Failed to parse asset index: ") + e.what()); return false; }
        if (!asset_index.contains("objects")) return true;

        std::vector<DownloadItem> items;
        items.reserve(asset_index["objects"].size());
        for (const auto& [name, object] : asset_index["objects"].items()) {
            std::string hash = object["hash"];
            std::string prefix = hash.substr(0, 2);
            DownloadItem it;
            it.url = "https://resources.download.minecraft.net/" + prefix + "/" + hash;
            it.dest = assets / "objects" / prefix / hash;
            it.sha1 = hash;
            it.label = name;
            it.size = json_file_size(object);
            items.push_back(std::move(it));
        }
        const bool assets_ok =
            parallel_download(std::move(items), "Assets", 16, pct_from, pct_to);
        if (assets_ok) {
            std::ofstream of(ok_marker, std::ios::binary | std::ios::trunc);
            if (of) of << index_sha << '\n';
        }
        return assets_ok;
    }
}

// [CreatorSS] Ultra FPS options.txt profile for integrated GPUs (Intel HD 520,
// Radeon iGPU, ...). Applied on every launch while the profile is enabled,
// so in-game tweaks to these keys are re-enforced. Unknown keys are ignored
// by Minecraft, so both the modern and the pre-1.13 particle key are written.
// extreme_potato adds the aggressive extras (mipmap levels 0).
namespace {
bool apply_ultra_fps_options(const fs::path& game_dir, bool extreme_potato) {
    fs::path opts = game_dir / "options.txt";
    std::vector<std::string> lines;
    std::map<std::string, size_t> index;
    {
        std::ifstream in(opts);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const size_t colon = line.find(':');
            if (colon != std::string::npos)
                index[line.substr(0, colon)] = lines.size();
            lines.push_back(line);
        }
    }
    auto set_kv = [&](const char* key, const char* value) {
        const std::string entry = std::string(key) + ":" + value;
        auto it = index.find(key);
        if (it != index.end()) {
            lines[it->second] = entry;
        } else {
            index[key] = lines.size();
            lines.push_back(entry);
        }
    };
    set_kv("renderDistance", "6");     // 6 chunks — inside the 6..8 sweet spot
    set_kv("simulationDistance", "5"); // lowest allowed value
    set_kv("enableVsync", "false");    // uncapped framerate
    set_kv("ao", "false");             // smooth lighting off ("minimal")
    set_kv("particles", "2");          // 0=all, 1=decreased, 2=minimal
    set_kv("particleSetting", "2");    // same option on older versions
    set_kv("entityShadows", "false");  // no entity shadows
    if (extreme_potato)
        set_kv("mipmapLevels", "0");   // no mipmaps — big iGPU texture savings

    std::error_code ec;
    fs::create_directories(game_dir, ec);
    std::ofstream out(opts, std::ios::binary | std::ios::trunc);
    if (!out) {
        LOG_ERROR("Cannot write " << opts.string());
        return false;
    }
    for (const auto& l : lines) out << l << '\n';
    if (!out.good()) {
        LOG_ERROR("Failed writing " << opts.string());
        return false;
    }
    LOG_INFO((extreme_potato ? "Extreme Potato options applied: "
                             : "Ultra FPS options applied: ")
             << opts.string());
    return true;
}
} // namespace

// Public wrapper: applies the FPS options profile without installing mods
// (used when Extreme Potato is enabled on vanilla / unsupported versions).
void MinecraftInstaller::apply_fps_options(const fs::path& game_dir,
                                           bool extreme_potato) {
    apply_ultra_fps_options(game_dir, extreme_potato);
}

// Вне namespace downloader
bool MinecraftInstaller::installPerformanceMods(const fs::path& game_dir, const std::string& mc_version,
                                                bool extreme_potato) {
    if (!MinecraftInstaller::supportsPerformanceMods(mc_version)) { LOG_INFO("Ultra FPS pack skipped: no performance mods exist for Minecraft " << mc_version); return true; }
    MinecraftInstaller::g_cancel_requested.store(false);
    downloader::reset_speed_state();
    try {
        fs::path mods_dir = game_dir / "mods";
        fs::create_directories(mods_dir);
        fs::path manifest_path = mods_dir / ".launcher-mods.json";
        json manifest = json::object();
        if (fs::exists(manifest_path)) { try { std::ifstream mf(manifest_path); mf >> manifest; } catch (...) { manifest = json::object(); } }
        // [CreatorSS] Ultra FPS profile: full Fabric performance pack fetched
        // from Modrinth (Fabric API is the library the pack depends on).
        // Every entry is version-matched per Minecraft version + Fabric
        // loader; a mod without a build for this version is skipped (and
        // its stale jar removed) instead of failing the whole pack.
        const std::pair<std::string, std::string> mods[] = {
            {"Fabric API", "fabric-api"},
            {"Sodium", "sodium"},
            {"Lithium", "lithium"},
            {"FerriteCore", "ferrite-core"},
            {"ImmediatelyFast", "immediatelyfast"},
            {"Entity Culling", "entityculling"},
            {"ModernFix", "modernfix"},
            {"BadOptimizations", "badoptimizations"},
            {"More Culling", "moreculling"},
            {"Noisium", "noisium"},
            {"Dynamic FPS", "dynamicfps"},
        };
        std::vector<downloader::DownloadItem> items;
        json new_manifest = json::object();
        for (const auto& [title, slug] : mods) {
            std::string api_url = "https://api.modrinth.com/v2/project/" + slug + "/version?game_versions=%5B%22" + mc_version + "%22%5D&loaders=%5B%22fabric%22%5D";
            json versions = downloader::download_json(api_url);
            if (!versions.is_array() || versions.empty()) {
                // Older Minecraft versions may lack a build of one of the
                // newer mods — skip it instead of failing the whole pack.
                LOG_WARN("Modrinth: no build of " << title << " for Minecraft "
                         << mc_version << " — skipped");
                const std::string stale = manifest.value(slug, std::string());
                if (!stale.empty()) {
                    std::error_code ec;
                    fs::remove(mods_dir / stale, ec);
                }
                continue;
            }
            const json* latest = &versions[0];
            std::string latest_date = versions[0].value("date_published", std::string());
            for (const auto& ver : versions) { std::string date = ver.value("date_published", std::string()); if (date > latest_date) { latest = &ver; latest_date = std::move(date); } }
            const json& v = *latest;
            const json* file = nullptr;
            if (v.contains("files") && v["files"].is_array()) {
                for (const auto& f : v["files"]) { if (f.value("primary", false)) { file = &f; break; } }
                if (!file && !v["files"].empty()) file = &v["files"][0];
            }
            if (!file || !file->contains("url")) { LOG_ERROR("Modrinth: malformed response for " << title); return false; }
            downloader::DownloadItem it;
            it.url = (*file)["url"].get<std::string>();
            it.dest = mods_dir / file->value("filename", slug + ".jar");
            if (file->contains("hashes") && (*file)["hashes"].contains("sha1")) it.sha1 = (*file)["hashes"]["sha1"].get<std::string>();
            it.label = title + " " + v.value("version_number", std::string());
            std::string old_file = manifest.value(slug, std::string());
            if (!old_file.empty() && old_file != it.dest.filename().string()) { std::error_code ec; fs::remove(mods_dir / old_file, ec); }
            new_manifest[slug] = it.dest.filename().string();
            items.push_back(std::move(it));
        }
        if (items.empty()) {
            downloader::set_install_error("No builds of the Ultra FPS pack found for Minecraft " + mc_version);
            return false;
        }
        if (!downloader::parallel_download(std::move(items), "Mods", 16, 45, 95)) return false;
        std::ofstream mf(manifest_path); mf << new_manifest.dump(2);
        // [CreatorSS] Apply the video-settings profile alongside the mods.
        apply_ultra_fps_options(game_dir, extreme_potato);
        LOG_INFO("Ultra FPS profile installed: Fabric API, Sodium, Lithium, "
                 "FerriteCore, ImmediatelyFast, Entity Culling, ModernFix, "
                 "BadOptimizations, More Culling, Noisium, Dynamic FPS "
                 "+ options.txt");
        return true;
    } catch (const std::exception& e) { LOG_ERROR("Mods install error: " << e.what()); return false; }
}
