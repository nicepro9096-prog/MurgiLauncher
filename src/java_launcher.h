#pragma once
#include <string>
#include "instance.h"

namespace JavaLauncher {

// Данные аутентификации для запуска игры.
// По умолчанию — офлайн/локальный аккаунт (token=null, userType=mojang),
// при microsoft=true передаются настоящий токен Minecraft Services,
// userType=msa и профильный UUID/никнейм.
struct AuthInfo {
    bool microsoft = false;
    std::string token = "null";
    std::string user_type = "mojang";
    std::string uuid;   // с дефисами; пусто = вычислить офлайн-UUID из ника
    std::string name;   // профильное имя; пусто = взять nickname_raw
};

    bool launch(const std::string& nickname_raw,
                const std::string& version_id,
                int memory_mb,
                bool wait_for_exit = false);

    bool launch(const Instance& inst, bool wait_for_exit = false,
                const AuthInfo* auth = nullptr);
    void open_url(const std::string& url);
}
