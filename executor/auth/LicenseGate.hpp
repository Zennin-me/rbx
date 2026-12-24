#pragma once
#include <windows.h>
#include <string>
#include <string_view>
namespace license_gate
{
    inline constexpr DWORD rejectedKey = ERROR_LOGON_FAILURE;

    // Returned by CheckVersion/login when bewst.me says this build is below the
    // minimum it accepts. Windows' ERROR_OLD_WIN_VERSION is a convenient,
    // stable code for "this version is too old".
    inline constexpr DWORD outdatedBuild = ERROR_OLD_WIN_VERSION;

    // Two non-empty lines, both HTTPS:
    //   1. the public LootLabs locker link the browser is sent to
    //   2. the claim/redeem API base, without a trailing slash
    struct Config
    {
        std::wstring locker;
        std::wstring api;
    };

    enum class ClaimResult
    {
        Pending,  // the LootLabs tasks are not complete yet
        Ready,    // a key was issued for this nonce
        Retry,    // transient failure; poll again
        Failed,   // permanent failure; try a new nonce
        Outdated  // the server refuses this build; update before continuing
    };

    // What bewst.me advertises as the current release.
    struct VersionInfo
    {
        DWORD latest = 0;    // newest published build
        DWORD minimum = 0;   // oldest build that may still launch
        std::wstring download;
        std::wstring channel;
    };

    Config ReadConfig(std::string_view text);

    // Parses the /api/lootlabs/version response. Returns false when the body is
    // not a usable version listing.
    bool ParseVersion(std::string_view body, VersionInfo& info);

    // Fetches the advertised version and compares `build` with it. Returns
    // ERROR_SUCCESS when the server answered, outdatedBuild when `build` is
    // below the minimum, or another Windows error when it could not be read.
    DWORD CheckVersion(const Config& config, DWORD build, VersionInfo& info);

    // Lowercase-hex 32 characters, as issued by the claim endpoint.
    bool ValidToken(std::wstring_view key);

    // 128 random bits, lowercase hex.
    std::string NewNonce();

    ClaimResult ParseClaim(std::string_view body, std::string& key);
    bool ParseRedeem(std::string_view body);

    // Parses the redeem response's launch session: {"status":"ok","session":"<64 hex>"}.
    bool ParseSession(std::string_view body, std::string& token);

    // One claim request. `status` receives the HTTP status, or 0 for a
    // transport failure.
    ClaimResult PollClaim(const Config& config, std::string_view nonce,
        std::string& key, DWORD& status);

    // Pre-registers the nonce so a postback cannot arrive before the loader has
    // claimed it. Returns ERROR_SUCCESS or a Windows error.
    DWORD RegisterNonce(const Config& config, std::string_view nonce, DWORD& status);

    // Verifies and burns the key. Uses the embedded configuration.
    DWORD RedeemKey(std::string_view configText, std::wstring_view key);

    // Verifies and burns the key, and receives the launch session the runtime
    // must consume. This is the entry point the loader uses.
    DWORD RedeemSession(std::string_view configText, std::wstring_view key, std::string& token);

    // Same as RedeemSession, and hands back the server's `expires` stamp
    // (unix seconds, 0 when the response omitted it) so a host can keep its own
    // launch record without inventing an expiry.
    DWORD RedeemSessionEx(std::string_view configText, std::wstring_view key,
        std::string& token, DWORD& expires);

    // Confirms and consumes a launch session. Single use: the runtime calls it
    // exactly once, before touching the driver or the game.
    DWORD VerifySession(std::string_view configText, std::string_view token);

    // The file is an opaque server-encrypted bearer credential. It lives next to
    // the executable; absence falls through to the ordinary unlock flow.
    enum class PremiumFileState { Missing, Ready, Invalid };
    PremiumFileState ReadPremiumFile(std::string& file);
    DWORD AuthorizePremium(const Config& config, std::string_view file, std::string& session);
}
