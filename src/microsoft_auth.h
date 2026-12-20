#pragma once
#include <string>

// Microsoft account sign-in (device-code flow) for Murgi Launcher.
//
// Flow: Microsoft device code -> Xbox Live -> XSTS -> Minecraft Services
// -> Mojang profile. The resulting Minecraft Services token is passed to
// the game as --accessToken with --userType msa. Offline/local accounts
// remain the default and need none of this.
namespace msa {

// Persisted session of a signed-in account (stored in launcher_settings.json).
struct Session {
    std::string refresh_token;     // MSA refresh token (scope offline_access)
    std::string mc_token;          // Minecraft Services access token
    long long   mc_expires_at = 0; // unix seconds when mc_token expires
    std::string uuid;              // Mojang profile id, dashed
    std::string name;              // Mojang profile name
};

struct DeviceCode {
    std::string device_code;
    std::string user_code;
    std::string verify_url;
    int interval = 5;     // seconds between polls
    int expires_in = 900; // total lifetime of the code
};

// Requests a new device code (fast HTTP call).
bool start_device_code(DeviceCode& out, std::string& err);

enum class PollStatus { Pending, Success, Error };

// One poll of the token endpoint. On Success the Session is fully filled
// (MSA tokens -> Xbox Live -> XSTS -> Minecraft Services -> Mojang profile).
PollStatus poll_device_code(const DeviceCode& dc, Session& out, std::string& err);

// Renews mc_token from Session::refresh_token (full Xbox/MC chain).
bool refresh_session(Session& s, std::string& err);

// True if mc_token stays valid for at least `skew` more seconds.
bool mc_token_valid(const Session& s, long long skew = 120);

} // namespace msa
