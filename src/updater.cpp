// ── CreatorSS automatic self-updater ──────────────────────────────────────
// See updater.h. Zero dependencies beyond libcurl + the project's TLS
// setup (curl_tls) — the update payload is the repo's Latest-release
// CreatorSS.exe (tag `latest`, published by .github/workflows).

#include "updater.h"
#include "curl_tls.h"
#include "logger.h"
#include "version.h"

#include <curl/curl.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <mutex>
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
#include <shellapi.h>
#endif

namespace updater {
namespace {

std::atomic<int> g_state{(int)State::Idle};
std::atomic<double> g_progress{0.0};
std::atomic<bool> g_check_started{false};
std::atomic<bool> g_update_started{false};
std::mutex g_mtx;
std::string g_latest;               // guarded by g_mtx

constexpr const char* kVersionUrl =
    "https://api.github.com/repos/nicepro9096-prog/MurgiLauncher/contents/VERSION";
constexpr const char* kExeUrl =
    "https://github.com/nicepro9096-prog/MurgiLauncher/releases/download/"
    "latest/CreatorSS.exe";

size_t write_string(void* ptr, size_t size, size_t nmemb, void* out) {
    const size_t n = size * nmemb;
    static_cast<std::string*>(out)->append(static_cast<const char*>(ptr), n);
    return n;
}

int xfer_progress(void* /*clientp*/, curl_off_t dltotal, curl_off_t dlnow,
                  curl_off_t /*ulTotal*/, curl_off_t /*ulNow*/) {
    if (dltotal > 0)
        g_progress.store((double)dlnow / (double)dltotal);
    return 0;
}

// Strict-enough "1.2.3" comparison: a > b component-wise.
bool semver_gt(const std::string& a, const std::string& b) {
    auto nums = [](const std::string& s, int out[3]) {
        out[0] = out[1] = out[2] = 0;
        int idx = 0;
        long v = 0;
        bool have = false;
        for (char c : s) {
            if (c >= '0' && c <= '9') { v = v * 10 + (c - '0'); have = true; }
            else if (c == '.') { if (idx < 3) out[idx++] = (int)v; v = 0; have = false; }
            else break;                       // stop at '-'/'+ '/junk
        }
        if (idx < 3 && have) out[idx] = (int)v;
    };
    int A[3], B[3];
    nums(a, A);
    nums(b, B);
    for (int i = 0; i < 3; ++i) {
        if (A[i] != B[i]) return A[i] > B[i];
    }
    return false;                             // equal → no update
}

std::string trim_copy(std::string s) {
    auto not_space = [](unsigned char c) { return !std::isspace(c); };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), not_space));
    s.erase(std::find_if(s.rbegin(), s.rend(), not_space).base(), s.end());
    return s;
}

#ifdef _WIN32
std::wstring module_path_w() {
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return buf;
}

std::wstring temp_dir_w() {
    wchar_t buf[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, buf);
    return buf;
}

// The bat runs under cmd.exe (ANSI): encode paths in the system codepage
// so non-ASCII user folders survive the round-trip.
std::string acp(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_ACP, 0, w.c_str(), (int)w.size(),
                                      nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_ACP, 0, w.c_str(), (int)w.size(), s.data(), n,
                        nullptr, nullptr);
    return s;
}
#endif

} // namespace

State state() { return (State)g_state.load(); }
double progress() { return g_progress.load(); }

std::string latest_version() {
    std::lock_guard<std::mutex> lk(g_mtx);
    return g_latest;
}

void start_check() {
    if (g_check_started.exchange(true)) return;
    std::thread([] {
        g_state.store((int)State::Checking);
        CURL* curl = curl_easy_init();
        if (!curl) { g_state.store((int)State::Idle); return; }
        curl_tls::apply(curl);
        std::string body;
        struct curl_slist* headers = curl_slist_append(
            nullptr, "Accept: application/vnd.github.raw");
        curl_easy_setopt(curl, CURLOPT_URL, kVersionUrl);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_string);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "CreatorSS/" APP_VERSION);
        const CURLcode rc = curl_easy_perform(curl);
        curl_easy_cleanup(curl);
        curl_slist_free_all(headers);
        if (rc != CURLE_OK) {
            // Silent: an offline start must never nag the user.
            LOG_WARN("updater: VERSION check failed: " << curl_easy_strerror(rc));
            g_state.store((int)State::Idle);
            return;
        }
        body = trim_copy(body);
        if (body.empty() || !semver_gt(body, APP_VERSION)) {
            LOG_INFO("updater: up to date (local " APP_VERSION ")");
            g_state.store((int)State::Idle);
            return;
        }
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            g_latest = body;
        }
        LOG_INFO("updater: " << body << " available (local " APP_VERSION ")");
        g_state.store((int)State::UpdateAvailable);
    }).detach();
}

void start_update() {
#ifdef _WIN32
    const State st = state();
    if (st != State::UpdateAvailable && st != State::Failed) return;
    if (g_update_started.exchange(true)) return;
    g_state.store((int)State::Downloading);
    g_progress.store(0.0);

    std::thread([] {
        const std::wstring exe_dst = temp_dir_w() + L"CreatorSS-update.exe";
        const std::wstring bat = temp_dir_w() + L"CreatorSS-update.bat";

        CURL* curl = curl_easy_init();
        bool ok = curl != nullptr;
        if (ok) {
            curl_tls::apply(curl);
            FILE* f = _wfopen(exe_dst.c_str(), L"wb");
            if (!f) ok = false;
            else {
                curl_easy_setopt(curl, CURLOPT_URL, kExeUrl);
                curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, fwrite);
                curl_easy_setopt(curl, CURLOPT_WRITEDATA, f);
                curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
                curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xfer_progress);
                curl_easy_setopt(curl, CURLOPT_XFERINFODATA, nullptr);
                curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
                curl_easy_setopt(curl, CURLOPT_TIMEOUT, 600L);
                curl_easy_setopt(curl, CURLOPT_USERAGENT, "CreatorSS/" APP_VERSION);
                const CURLcode rc = curl_easy_perform(curl);
                fclose(f);
                ok = (rc == CURLE_OK);
                if (!ok) LOG_ERROR("updater: download failed: "
                                   << curl_easy_strerror(rc));
            }
            curl_easy_cleanup(curl);
        }
        if (!ok) {
            DeleteFileW(exe_dst.c_str());
            g_update_started.store(false);   // banner click may retry
            g_state.store((int)State::Failed);
            return;
        }

        // ── Self-replacing bat: wait for our PID, swap, relaunch, self-del ─
        const std::wstring exe_path = module_path_w();
        const DWORD pid = GetCurrentProcessId();
        std::string bat_body;
        bat_body += "@echo off\r\nsetlocal\r\n";
        bat_body += ":wait\r\n";
        bat_body += "tasklist /FI \"PID eq " + std::to_string(pid) +
                    "\" 2>nul | find \"" + std::to_string(pid) + "\" >nul\r\n";
        bat_body += "if not errorlevel 1 (timeout /t 1 /nobreak >nul & goto wait)\r\n";
        bat_body += "copy /Y \"" + acp(exe_dst) + "\" \"" + acp(exe_path) +
                    "\" >nul\r\n";
        bat_body += "if errorlevel 1 (echo copy failed & pause & exit /b 1)\r\n";
        bat_body += "start \"\" \"" + acp(exe_path) + "\"\r\n";
        bat_body += "(goto) 2>nul & del \"%~f0\"\r\n";

        FILE* bf = _wfopen(bat.c_str(), L"wb");
        if (!bf) {
            g_update_started.store(false);
            g_state.store((int)State::Failed);
            return;
        }
        fwrite(bat_body.data(), 1, bat_body.size(), bf);
        fclose(bf);

        // Launch the bat detached — it outlives this process.
        std::wstring cmd = L"cmd.exe /c \"" + bat + L"\"";
        std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
        cmd_buf.push_back(0);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        const BOOL spawned = CreateProcessW(
            nullptr, cmd_buf.data(), nullptr, nullptr, FALSE,
            DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP, nullptr,
            temp_dir_w().c_str(), &si, &pi);
        if (spawned) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            LOG_INFO("updater: update staged, launcher will restart");
            g_state.store((int)State::Ready);
        } else {
            LOG_ERROR("updater: failed to spawn update.bat (err "
                      << GetLastError() << ")");
            g_update_started.store(false);
            g_state.store((int)State::Failed);
        }
    }).detach();
#else
    g_state.store((int)State::Failed);   // self-update is Windows-only
#endif
}

} // namespace updater
