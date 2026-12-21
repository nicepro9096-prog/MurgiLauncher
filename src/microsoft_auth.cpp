#include "microsoft_auth.h"
#include "curl_tls.h"
#include "logger.h"

#include <curl/curl.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cctype>
#include <initializer_list>
#include <mutex>
#include <sstream>
#include <utility>

using json = nlohmann::json;

namespace msa {
namespace {

// Client id of the official Minecraft launcher (public client, device-code
// flow is enabled for it; used by many open-source launchers).
constexpr const char* kClientId = "00000000-4097-4003-95f8-5087afd303c5";
constexpr const char* kMsaScope = "XboxLive.signin offline_access";

constexpr const char* kDeviceCodeUrl =
    "https://login.microsoftonline.com/consumers/oauth2/v2.0/devicecode";
constexpr const char* kTokenUrl =
    "https://login.microsoftonline.com/consumers/oauth2/v2.0/token";
constexpr const char* kXblAuthUrl = "https://user.auth.xboxlive.com/user/authenticate";
constexpr const char* kXstsUrl = "https://xsts.auth.xboxlive.com/xsts/authorize";
constexpr const char* kMcAuthUrl =
    "https://api.minecraftservices.com/authentication/login_with_xbox";
constexpr const char* kMcProfileUrl = "https://api.minecraftservices.com/minecraft/profile";

long long now_unix() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

size_t write_cb(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* s = static_cast<std::string*>(userdata);
    s->append(static_cast<char*>(ptr), size * nmemb);
    return size * nmemb;
}

std::once_flag g_curl_once;
void ensure_curl_global() {
    std::call_once(g_curl_once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}
bool apply_tls(CURL* curl) {
    ensure_curl_global();
    return curl_tls::apply(curl);
}

std::string url_encode(const std::string& in) {
    std::string out;
    out.reserve(in.size() * 3);
    for (unsigned char c : in) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            static const char* kHex = "0123456789ABCDEF";
            out += '%';
            out += kHex[(c >> 4) & 0xF];
            out += kHex[c & 0xF];
        }
    }
    return out;
}

// Generic HTTP POST. `post_fields` is sent verbatim as
// application/x-www-form-urlencoded when `json_body` is empty, otherwise
// `json_body` is sent as application/json (with optional bearer token).
bool http_post(const std::string& url,
               const std::string& post_fields,
               const std::string& json_body,
               const std::string& bearer,
               long& http_code,
               std::string& body,
               std::string& err) {
    ensure_curl_global();
    CURL* curl = curl_easy_init();
    if (!curl) {
        err = "curl_easy_init failed";
        return false;
    }
    apply_tls(curl);
    body.clear();
    struct curl_slist* headers = nullptr;
    if (!json_body.empty()) {
        headers = curl_slist_append(headers, "Content-Type: application/json");
        if (!bearer.empty()) {
            std::string auth = "Authorization: Bearer " + bearer;
            headers = curl_slist_append(headers, auth.c_str());
        }
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json_body.c_str());
    } else {
        headers = curl_slist_append(headers, "Content-Type: application/x-www-form-urlencoded");
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, post_fields.c_str());
    }
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "CreatorSS/1.1.0");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    CURLcode rc = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    if (rc != CURLE_OK) {
        err = std::string("network error: ") + curl_easy_strerror(rc);
        return false;
    }
    return true;
}

bool http_get(const std::string& url, const std::string& bearer,
              long& http_code, std::string& body, std::string& err) {
    ensure_curl_global();
    CURL* curl = curl_easy_init();
    if (!curl) {
        err = "curl_easy_init failed";
        return false;
    }
    apply_tls(curl);
    body.clear();
    struct curl_slist* headers = nullptr;
    if (!bearer.empty()) {
        std::string auth = "Authorization: Bearer " + bearer;
        headers = curl_slist_append(headers, auth.c_str());
    }
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "CreatorSS/1.1.0");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    CURLcode rc = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    if (rc != CURLE_OK) {
        err = std::string("network error: ") + curl_easy_strerror(rc);
        return false;
    }
    return true;
}

json parse_json(const std::string& body) {
    return json::parse(body, nullptr, false);
}

std::string xerr_text(long long xerr) {
    switch (xerr) {
        case 2148916233: return "this Microsoft account has no Xbox profile";
        case 2148916235: return "Xbox Live is not available in your country/region";
        case 2148916236: return "adult verification required for this account";
        case 2148916237: return "child Xbox account needs a family member to sign in";
        case 2148916238: return "Xbox Live is not available in your country/region";
        case 2148916239: return "Xbox account restrictions block the sign-in";
        default: return "Xbox Live error " + std::to_string(xerr);
    }
}

// MSA access token -> Xbox Live token -> XSTS token -> Minecraft token.
bool msa_to_mc(const std::string& msa_token, Session& s, std::string& err) {
    long code = 0;

    // 1. Xbox Live user authentication.
    {
        json body = {
            {"Properties", {{"AuthMethod", "RPS"},
                           {"SiteName", "user.auth.xboxlive.com"},
                           {"RpsTicket", "d=" + msa_token}}},
            {"RelyingParty", "http://auth.xboxlive.com"},
            {"TokenType", "JWT"},
        };
        std::string resp;
        if (!http_post(kXblAuthUrl, "", body.dump(), "", code, resp, err)) return false;
        json j = parse_json(resp);
        if (code != 200 || !j.is_object() || !j.contains("Token")) {
            err = "Xbox Live authentication failed (HTTP " + std::to_string(code) + ")";
            return false;
        }
        std::string xbl_token = j["Token"].get<std::string>();

        // 2. XSTS authorization for Minecraft Services.
        json xsts_body = {
            {"Properties", {{"SandboxId", "RETAIL"},
                           {"UserTokens", json::array({xbl_token})}}},
            {"RelyingParty", "rp://api.minecraftservices.com/"},
        };
        if (!http_post(kXstsUrl, "", xsts_body.dump(), "", code, resp, err)) return false;
        json xj = parse_json(resp);
        if (code != 200 || !xj.is_object() || !xj.contains("Token")) {
            long long xerr = 0;
            if (xj.is_object() && xj.contains("XErr")) {
                try { xerr = xj["XErr"].get<long long>(); } catch (...) {}
            }
            err = xerr ? xerr_text(xerr)
                       : "XSTS authorization failed (HTTP " + std::to_string(code) + ")";
            return false;
        }
        std::string xsts_token = xj["Token"].get<std::string>();

        // 3. Minecraft Services token.
        json mc_body = {{"userToken", xsts_token},
                        {"identityProvider", "microsoft"}};
        if (!http_post(kMcAuthUrl, "", mc_body.dump(), "", code, resp, err)) return false;
        json mj = parse_json(resp);
        if (code != 200 || !mj.is_object() || !mj.contains("access_token")) {
            err = "Minecraft Services sign-in failed (HTTP " + std::to_string(code) + ")";
            return false;
        }
        s.mc_token = mj["access_token"].get<std::string>();
        long long expires_in = 86400;
        try { expires_in = mj.value("expires_in", 86400); } catch (...) {}
        s.mc_expires_at = now_unix() + expires_in;
        return true;
    }
}

std::string dashed_uuid(const std::string& raw) {
    if (raw.size() == 32) {
        return raw.substr(0, 8) + "-" + raw.substr(8, 4) + "-" +
               raw.substr(12, 4) + "-" + raw.substr(16, 4) + "-" + raw.substr(20);
    }
    return raw;
}

bool fetch_profile(Session& s, std::string& err) {
    long code = 0;
    std::string resp;
    if (!http_get(kMcProfileUrl, s.mc_token, code, resp, err)) return false;
    json j = parse_json(resp);
    if (code != 200 || !j.is_object() || !j.contains("id") || !j.contains("name")) {
        err = "could not load the Minecraft profile (HTTP " + std::to_string(code) +
              ") — does this account own Minecraft?";
        return false;
    }
    s.uuid = dashed_uuid(j["id"].get<std::string>());
    s.name = j["name"].get<std::string>();
    return true;
}

std::string form_fields(std::initializer_list<std::pair<std::string, std::string>> kv) {
    std::ostringstream os;
    bool first = true;
    for (const auto& p : kv) {
        if (!first) os << '&';
        first = false;
        os << url_encode(p.first) << '=' << url_encode(p.second);
    }
    return os.str();
}

} // namespace

bool start_device_code(DeviceCode& out, std::string& err) {
    long code = 0;
    std::string resp;
    std::string fields = form_fields({{"client_id", kClientId}, {"scope", kMsaScope}});
    if (!http_post(kDeviceCodeUrl, fields, "", "", code, resp, err)) return false;
    json j = parse_json(resp);
    if (code != 200 || !j.is_object() || !j.contains("device_code") ||
        !j.contains("user_code")) {
        err = "device code request failed (HTTP " + std::to_string(code) + ")";
        return false;
    }
    out.device_code = j.value("device_code", std::string());
    out.user_code = j.value("user_code", std::string());
    out.verify_url = j.value("verification_uri", std::string("https://microsoft.com/link"));
    out.interval = j.value("interval", 5);
    out.expires_in = j.value("expires_in", 900);
    if (out.device_code.empty() || out.user_code.empty()) {
        err = "malformed device code response";
        return false;
    }
    return true;
}

PollStatus poll_device_code(const DeviceCode& dc, Session& out, std::string& err) {
    long code = 0;
    std::string resp;
    std::string fields = form_fields({{"grant_type", "urn:ietf:params:oauth:grant-type:device_code"},
                                      {"client_id", kClientId},
                                      {"device_code", dc.device_code}});
    if (!http_post(kTokenUrl, fields, "", "", code, resp, err))
        return PollStatus::Error;
    json j = parse_json(resp);
    if (j.is_object() && j.contains("access_token") && j.contains("refresh_token")) {
        out.refresh_token = j.value("refresh_token", std::string());
        out.mc_token.clear();
        out.mc_expires_at = 0;
        std::string msa_token = j.value("access_token", std::string());
        if (!msa_to_mc(msa_token, out, err)) return PollStatus::Error;
        if (!fetch_profile(out, err)) return PollStatus::Error;
        LOG_INFO("Microsoft account signed in: " << out.name << " (" << out.uuid << ")");
        return PollStatus::Success;
    }
    const std::string e = j.is_object() ? j.value("error", std::string()) : std::string();
    if (e == "authorization_pending" || e == "slow_down")
        return PollStatus::Pending;
    if (e == "access_denied") {
        err = "sign-in was declined in the browser";
        return PollStatus::Error;
    }
    if (e == "expired_token") {
        err = "the device code expired — try again";
        return PollStatus::Error;
    }
    err = j.is_object() && j.contains("error_description")
              ? j.value("error_description", std::string("token poll failed"))
              : ("token poll failed (HTTP " + std::to_string(code) + ")");
    return PollStatus::Error;
}

bool refresh_session(Session& s, std::string& err) {
    if (s.refresh_token.empty()) {
        err = "no saved Microsoft session";
        return false;
    }
    long code = 0;
    std::string resp;
    std::string fields = form_fields({{"grant_type", "refresh_token"},
                                      {"client_id", kClientId},
                                      {"refresh_token", s.refresh_token},
                                      {"scope", kMsaScope}});
    if (!http_post(kTokenUrl, fields, "", "", code, resp, err)) return false;
    json j = parse_json(resp);
    if (code != 200 || !j.is_object() || !j.contains("access_token")) {
        err = "Microsoft session refresh failed (HTTP " + std::to_string(code) + ")";
        return false;
    }
    // Keep the old refresh token if the response did not rotate it.
    if (j.contains("refresh_token"))
        s.refresh_token = j.value("refresh_token", s.refresh_token);
    if (!msa_to_mc(j.value("access_token", std::string()), s, err)) return false;
    LOG_INFO("Microsoft session refreshed");
    return true;
}

bool mc_token_valid(const Session& s, long long skew) {
    if (s.mc_token.empty() || s.mc_expires_at <= 0) return false;
    return now_unix() + skew < s.mc_expires_at;
}

} // namespace msa
