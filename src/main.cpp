#include "launcher.h"
#include "curl_tls.h"
#include "logger.h"
#include "single_instance.h"

#include <iostream>
#include <curl/curl.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <string>
#include <vector>
#endif

int main(int argc, char** argv) {
    // 1. СНАЧАЛА инициализируем логгер. Теперь мы увидим любые ошибки.
    logger::init(argc > 0 ? argv[0] : nullptr);

    // 2. Используем RAII для блокировки. Деструктор сам вызовет release().
    single_instance::InstanceLock instance_lock;
    
    if (!instance_lock.is_acquired()) {
        LOG_WARN("Another instance is already running — exiting");
#ifdef _WIN32
        MessageBoxW(nullptr,
                    L"CreatorSS is already running.",
                    L"CreatorSS",
                    MB_OK | MB_ICONINFORMATION);
#endif
        return 0;
    }

    // 3. Инициализация TLS
    curl_tls::initialize();

    try {
        Launcher launcher;
        launcher.init();

        // Главный цикл
        while (!launcher.should_close()) {
            launcher.render();
        }

        LOG_INFO("Launcher closed gracefully");
    } catch (const std::exception& e) {
        LOG_ERROR("Fatal error: " << e.what());
        curl_global_cleanup(); // Очищаем curl при ошибке
        return 1;
    }

    // Очистка при успешном завершении
    curl_global_cleanup(); 
    return 0;
    
    // При выходе из функции сработает деструктор instance_lock и снимет блокировку.
}

#ifdef _WIN32
// GUI-subsystem entry point: CreatorSS is built with WIN32/-mwindows (no
// console window), so the CRT calls WinMain instead of main(). Rebuild a
// narrow argv from the wide command line (ACP — same encoding the CRT
// would have produced) and hand off to the regular main() so logger init,
// single-instance locking and argument handling behave identically.
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    int argc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::string> args;
    std::vector<char*> argv;
    if (wargv) {
        args.reserve(argc > 0 ? static_cast<size_t>(argc) : 0);
        for (int i = 0; i < argc; ++i) {
            const int n = WideCharToMultiByte(CP_ACP, 0, wargv[i], -1,
                                              nullptr, 0, nullptr, nullptr);
            std::string s(n > 1 ? static_cast<size_t>(n - 1) : 0, '\0');
            if (n > 1)
                WideCharToMultiByte(CP_ACP, 0, wargv[i], -1, s.data(), n,
                                    nullptr, nullptr);
            args.push_back(std::move(s));
        }
        LocalFree(wargv);
    }
    for (auto& s : args) argv.push_back(s.data());
    argv.push_back(nullptr);
    return main(argc, argv.data());
}
#endif