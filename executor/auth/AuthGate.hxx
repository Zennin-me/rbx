#pragma once
// Single entry point for the bewst.me licence system.
//
//   #include <auth/AuthGate.hxx>
//   if (!auth_gate::require()) return 0;   // console loader, key burned here
//
// Three compile-time shapes, selected by defines, so the same sources serve a
// release build, a tester build and a debug build:
//
//   (nothing)         LootLabs / bewst.me flow: version floor, browser unlock,
//                     key redeem through license_prompt::login
//   BEWST_KEY_AUTH    plain test-key list fetched over HTTPS (KeyGate.hxx)
//   BEWST_AUTH_NONE   no gate at all - for local development only
//
// BEWST_DEV implies BEWST_AUTH_NONE, matching the loaders that use that define
// for their verbose builds.

#include <cstdio>
#include <string>
#include <string_view>
#include <windows.h>

#include "Version.hpp"

#if defined(BEWST_DEV) && !defined(BEWST_AUTH_NONE) && !defined(BEWST_KEY_AUTH)
#define BEWST_AUTH_NONE
#endif

#if defined(BEWST_KEY_AUTH)
#include "KeyGate.hxx"
#elif !defined(BEWST_AUTH_NONE)
#include "LicenseGate.hpp"
#include "LicenseFlow.hpp"
#include "LicensePrompt.hpp"
#endif

namespace auth_gate {

// Resource 103 (RCDATA) holds the two-line config: locker link, API base.
// ReadConfig rejects anything that is not two printable, absolute HTTPS URLs.
// Defined in every shape so host code can inspect its own bundled config in
// dev-only checks, including builds where the gate is compiled out.
inline std::string_view embedded_config() {
    const HMODULE module = GetModuleHandleW(nullptr);
    const HRSRC resource = FindResourceW(module, MAKEINTRESOURCEW(103), MAKEINTRESOURCEW(10));
    if (!resource) return {};

    const HGLOBAL loaded = LoadResource(module, resource);
    const auto* text = static_cast<const char*>(LockResource(loaded));
    return text ? std::string_view(text, SizeofResource(module, resource)) : std::string_view{};
}

#ifdef BEWST_AUTH_NONE

inline bool require() {
    std::puts("auth: gate disabled in this build (BEWST_AUTH_NONE/BEWST_DEV)");
    return true;
}

inline bool require_session(std::string& token) {
    token.clear();
    return require();
}

#elif defined(BEWST_KEY_AUTH)

// Test-key build: one key typed per run, checked against a list served over
// HTTPS. Nothing about the machine is sent - the request only downloads the
// list. See KeyGate.hxx for the host and path constants.
inline bool require() {
    return key_gate::require();
}

inline bool require_session(std::string& token) {
    token.clear();
    return require();
}

#else

namespace detail {

inline bool try_premium(const license_gate::Config& config, std::string& issued) {
    std::string file;
    const auto state = license_gate::ReadPremiumFile(file);
    if (state == license_gate::PremiumFileState::Missing) return false;
    if (state == license_gate::PremiumFileState::Invalid) {
        std::puts("Premium file is invalid. Continuing with the regular unlock.");
        return false;
    }
    const DWORD result = license_gate::AuthorizePremium(config, file, issued);
    if (!file.empty()) SecureZeroMemory(file.data(), file.size());
    file.clear();
    if (result == ERROR_SUCCESS && !issued.empty()) {
        std::puts("Premium access verified.");
        return true;
    }
    std::puts("Premium access could not be verified. Continuing with the regular unlock.");
    return false;
}

// Shared prologue: config + version floor. Returns ERROR_SUCCESS when the
// caller may go on to the interactive login.
inline DWORD preflight(std::string_view text, license_gate::Config& config) {
    if (text.empty()) {
        std::puts("licence configuration missing - resource 103 was not compiled in");
        return ERROR_NOT_FOUND;
    }

    config = license_gate::ReadConfig(text);
    if (config.api.empty()) {
        std::puts("licence configuration is invalid");
        return ERROR_BAD_CONFIGURATION;
    }

    license_gate::VersionInfo info{};
    const DWORD checked = license_gate::CheckVersion(config, bewst::buildNumber, info);
    if (checked == license_gate::outdatedBuild) {
        std::printf("This build is out of date (minimum %lu). Download the latest from "
                    "https://bewst.me and try again.\n",
                    static_cast<unsigned long>(info.minimum));
        return license_gate::outdatedBuild;
    }
    if (checked != ERROR_SUCCESS) {
        std::puts("Could not reach the licence server. Check your connection and try again.");
        return checked;
    }
    return ERROR_SUCCESS;
}

} // namespace detail

// Verifies and burns a key. Use this when the loader has no second stage that
// needs to prove the launch later.
inline bool require() {
    const auto text = embedded_config();
    license_gate::Config config;
    if (detail::preflight(text, config) != ERROR_SUCCESS) return false;

    std::string premiumSession;
    if (detail::try_premium(config, premiumSession)) return true;

    const DWORD authorized = license_prompt::login(config, config.locker,
        [text](wchar_t* key) { return license_gate::RedeemKey(text, key); });

    if (authorized != ERROR_SUCCESS) return false;
    std::puts("");
    return true;
}

// Verifies and burns a key, and hands back the single-use launch session the
// rest of the loader must consume with VerifySession right before it touches
// the driver or the game. Single use means: call VerifySession once, never
// retry it with the same token, and never cache the token across runs.
inline bool require_session(std::string& token) {
    token.clear();

    const auto text = embedded_config();
    license_gate::Config config;
    if (detail::preflight(text, config) != ERROR_SUCCESS) return false;

    if (detail::try_premium(config, token)) return true;
    token.clear();

    std::string issued;
    const DWORD authorized = license_prompt::login(config, config.locker,
        [text, &issued](wchar_t* key) {
            return license_gate::RedeemSession(text, key, issued);
        });

    if (authorized != ERROR_SUCCESS || issued.empty()) return false;
    token = std::move(issued);
    std::puts("");
    return true;
}

#endif

} // namespace auth_gate

namespace auth_gate {

// Consume the launch session handed out by require_session(), exactly once,
// immediately before the loader knows it is going to do the sensitive work.
// Single use: a second call with the same token is refused by the server.
// In the key-gate and no-gate builds there is no session, so this is a no-op
// and the host code stays free of defines.
inline bool consume_session(std::string_view token) {
#if defined(BEWST_KEY_AUTH) || defined(BEWST_AUTH_NONE)
    (void)token;
    return true;
#else
    return license_gate::VerifySession(embedded_config(), token) == ERROR_SUCCESS;
#endif
}

} // namespace auth_gate
