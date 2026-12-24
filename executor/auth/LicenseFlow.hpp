#pragma once
#include <windows.h>
#include <functional>
#include <string>
#include <string_view>
#include "LicenseGate.hpp"
namespace license_flow
{
    // Start on our origin so the browser receives the launch-session cookie
    // before being redirected to the task provider.
    std::wstring LaunchUrl(const license_gate::Config& config, std::string_view nonce);

    // Outcome of waiting for one launch's nonce.
    enum class Wait
    {
        Ready,      // a key was issued for this nonce
        TimedOut,   // the tasks were not finished before the deadline
        Cancelled,  // the user pressed Q
        Failed,     // the server refused this nonce outright
        Outdated    // the server says this build must be updated
    };

    // A pending or transient claim means "not yet". Only Ready or Failed end the
    // poll for a nonce; treating Pending as final made the login loop open a new
    // locker on every poll, which opened a tab every couple of seconds.
    constexpr bool keeps_polling(license_gate::ClaimResult result)
    {
        return result == license_gate::ClaimResult::Pending
            || result == license_gate::ClaimResult::Retry;
    }
    // Polls the claim endpoint for this launch's nonce until it is ready, the
    // deadline passes, or `cancel` returns true. Exactly one locker corresponds
    // to one call.
    Wait wait_for_key(const license_gate::Config& config, const std::string& nonce,
        std::string& key, bool (*cancel)());

    // Top-level login. Opens the locker, waits for the key, redeems it through
    // `authorize` (the DLL entry point, or the injected remote call). A locker is
    // only opened again when the user explicitly asks for a fresh link.
    DWORD login(const license_gate::Config& config, const std::wstring& locker,
        const std::function<DWORD(wchar_t*)>& authorize);

    // True if the user pressed Q in the console, consuming that key press.
    // Shared with the loader so waiting for a game client uses the same input.
    bool quit_requested();
}
