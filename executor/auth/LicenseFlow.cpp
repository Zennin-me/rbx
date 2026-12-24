#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "LicenseFlow.hpp"
#include "Version.hpp"
#include <shellapi.h>
#pragma comment(lib, "Shell32.lib")

namespace license_flow
{
    namespace
    {
        constexpr DWORD pollInterval = 2000;
        constexpr DWORD pollTimeout = 300000;

        void console_text(std::wstring_view text)
        {
            DWORD written = 0;
            WriteConsoleW(GetStdHandle(STD_OUTPUT_HANDLE), text.data(), DWORD(text.size()),
                &written, nullptr);
        }

        // True when the user pressed Q, consuming the key press so it is not
        // seen again by the next wait.
        bool consume_quit()
        {
            const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
            if (!input || input == INVALID_HANDLE_VALUE) return false;
            for (;;)
            {
                DWORD available = 0;
                if (!GetNumberOfConsoleInputEvents(input, &available) || !available) return false;
                INPUT_RECORD record{};
                DWORD read = 0;
                if (!ReadConsoleInputW(input, &record, 1, &read) || read != 1) return false;
                if (record.EventType != KEY_EVENT || !record.Event.KeyEvent.bKeyDown) continue;
                const wchar_t c = record.Event.KeyEvent.uChar.UnicodeChar;
                if (c == L'q' || c == L'Q') return true;
            }
        }

        // A launch must never open a locker more than once per user action. This
        // cap is defence in depth: a future loop bug would otherwise open a tab
        // every poll interval, which is what a Pending-as-final mistake did.
        constexpr int maxLockerOpens = 3;

        void open_locker(const std::wstring& url)
        {
            console_text(L"Copy this unlock link into your browser if the page does not open:\n");
            console_text(url);
            console_text(L"\nKeep the task page and return page in the same browser profile.\n\n");
            static int opened = 0;
            if (++opened > maxLockerOpens)
            {
                console_text(L"Not opening another LootLabs tab automatically.\n"
                             L"Open this link yourself if you still need one:\n");
                console_text(url);
                console_text(L"\n\n");
                return;
            }

            const auto result = ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr,
                SW_SHOWNORMAL);
            if (reinterpret_cast<INT_PTR>(result) <= 32)
            {
                console_text(L"Open this link in your browser to unlock a key:\n");
                console_text(url);
                console_text(L"\n\n");
            }
        }
    }

    std::wstring LaunchUrl(const license_gate::Config& config, std::string_view nonce)
    {
        return config.api + L"/api/lootlabs/begin?nonce="
            + std::wstring(nonce.begin(), nonce.end()) + L"&build="
            + std::to_wstring(bewst::buildNumber) + L"&channel=" + bewst::releaseChannel;
    }

    Wait wait_for_key(const license_gate::Config& config, const std::string& nonce,
        std::string& key, bool (*cancel)())
    {
        const ULONGLONG deadline = GetTickCount64() + pollTimeout;
        unsigned long waited = 0;
        for (;;)
        {
            if (cancel && cancel()) return Wait::Cancelled;

            DWORD status = 0;
            const auto result = license_gate::PollClaim(config, nonce, key, status);
            if (result == license_gate::ClaimResult::Ready) return Wait::Ready;
            if (result == license_gate::ClaimResult::Failed) return Wait::Failed;
            if (result == license_gate::ClaimResult::Outdated) return Wait::Outdated;
            if (!keeps_polling(result)) return Wait::Failed;

            if (GetTickCount64() >= deadline) return Wait::TimedOut;
            Sleep(pollInterval);
            waited += pollInterval / 1000;
            if (waited && waited % 60 == 0)
                console_text(L"Still waiting for the tasks to be completed...\n");
        }
    }

    bool quit_requested()
    {
        return consume_quit();
    }

    // Asks before opening another locker. Nothing in the login flow opens a tab
    // on its own, so a server that keeps answering "pending" or "failed" can
    // never produce a burst of windows.
    bool retry_requested()
    {
        console_text(L"Press Enter to open a fresh LootLabs link, or Q and Enter to quit.\n");
        const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
        if (!input || input == INVALID_HANDLE_VALUE) return false;
        wchar_t buffer[8]{};
        DWORD read = 0;
        if (!ReadConsoleW(input, buffer, 8, &read, nullptr) || !read) return false;
        return buffer[0] != L'q' && buffer[0] != L'Q';
    }

    DWORD login(const license_gate::Config& config, const std::wstring& locker,
        const std::function<DWORD(wchar_t*)>& authorize)
    {
        // The server owns the provider destination and establishes the browser session.
        (void)locker;
        for (;;)
        {
            const std::string nonce = license_gate::NewNonce();
            if (nonce.empty()) return ERROR_GEN_FAILURE;

            console_text(L"bewst.me | Roblox executor\n"
                         L"Opening LootLabs in your browser...\n"
                         L"Complete the tasks on that page, then wait here.\n"
                         L"This window unlocks the app automatically once the tasks finish.\n"
                         L"Press Q and Enter to quit.\n\n");

            // Register first so a fast postback cannot outrun the claim poll.
            DWORD registered = 0;
            const DWORD registration = license_gate::RegisterNonce(config, nonce, registered);
            if (registration != ERROR_SUCCESS || registered != 200)
            {
                console_text(L"Could not start the unlock session. Check your connection and try again.\n");
                if (registration != ERROR_SUCCESS) return registration;
                return registered == 426 ? license_gate::outdatedBuild : ERROR_SERVICE_NOT_ACTIVE;
            }
            open_locker(LaunchUrl(config, nonce));

            std::string key;
            const auto claim = wait_for_key(config, nonce, key, consume_quit);

            if (claim == Wait::Cancelled)
            {
                console_text(L"Quit while waiting. No key was issued.\n");
                return ERROR_CANCELLED;
            }

            if (claim == Wait::Outdated)
            {
                console_text(L"This build is out of date.\n"
                             L"Download the latest loader from https://bewst.me and try again.\n");
                return license_gate::outdatedBuild;
            }

            if (claim == Wait::Ready)
            {
                console_text(L"Key unlocked. Verifying with the server...\n");
                std::wstring wide(key.begin(), key.end());
                const DWORD result = authorize(wide.data());
                SecureZeroMemory(wide.data(), wide.size() * sizeof(wchar_t));
                SecureZeroMemory(key.data(), key.size());

                if (result == ERROR_SUCCESS)
                {
                    console_text(L"Key accepted.\n");
                    return result;
                }
                if (result != license_gate::rejectedKey)
                {
                    console_text(L"Could not verify the key. Check your connection and try again.\n"
                                 L"This unlock is still valid, so no new tasks are needed yet.\n\n");
                    return result;
                }
                console_text(L"The server rejected that key.\n\n");
            }
            else if (claim == Wait::TimedOut)
            {
                console_text(L"That LootLabs link was not completed in time.\n"
                             L"If you closed the page early, the key was not issued.\n\n");
            }
            else
            {
                console_text(L"This LootLabs link can no longer be used.\n\n");
            }

            if (!retry_requested())
            {
                console_text(L"Cancelled. No key was issued.\n");
                return ERROR_CANCELLED;
            }
        }
    }
}
