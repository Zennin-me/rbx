#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "auth_cli.hpp"

#include <Windows.h>
#include <shellapi.h>
#include <sddl.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#include <auth/AuthGate.hxx>

#if defined(BEWST_DEV) || defined(BEWST_AUTH_NONE)
#define RBX_AUTH_OFF 1
#else
#define RBX_AUTH_OFF 0
#endif

namespace auth_cli
{
    namespace
    {
        // Server-stamped expiry is used when the redeem response carries one.
        // Premium credentials and older responses do not, so the record falls
        // back to a fixed window instead of inventing a permanent pass.
        constexpr unsigned long long fallbackTtl = 12ull * 60ull * 60ull;
        constexpr size_t maxRecord = 2048;

        struct Record
        {
            std::string tier = "locker";
            std::string token;
            unsigned long long issued = 0;
            unsigned long long expires = 0;
            bool consumed = false;
        };

        unsigned long long now_unix()
        {
            FILETIME stamp{};
            GetSystemTimeAsFileTime(&stamp);
            ULARGE_INTEGER value{};
            value.LowPart = stamp.dwLowDateTime;
            value.HighPart = stamp.dwHighDateTime;
            constexpr unsigned long long epoch = 116444736000000000ull;
            return value.QuadPart > epoch ? (value.QuadPart - epoch) / 10000000ull : 0;
        }

        std::wstring environment(const wchar_t* name)
        {
            wchar_t buffer[32768]{};
            const DWORD length = GetEnvironmentVariableW(name, buffer, DWORD(sizeof(buffer) / sizeof(buffer[0])));
            if (!length || length >= sizeof(buffer) / sizeof(buffer[0])) return {};
            return std::wstring(buffer, length);
        }

        std::wstring auth_dir()
        {
            const std::wstring base = environment(L"LOCALAPPDATA");
            return base.empty() ? std::wstring{} : base + L"\\bewst.me\\auth";
        }

        std::wstring record_path()
        {
            const std::wstring dir = auth_dir();
            return dir.empty() ? std::wstring{} : dir + L"\\authorization.json";
        }

        // The record carries a bearer token, so the folder is owner-only. A
        // refused DACL (unusual ACL on LOCALAPPDATA) must not fail the unlock:
        // the folder is already per-user, so this stays best effort.
        bool secure_dir(const std::wstring& path)
        {
            if (!CreateDirectoryW(path.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
                return false;
            PSECURITY_DESCRIPTOR descriptor = nullptr;
            if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
                    L"D:P(A;OICI;FA;;;OW)", SDDL_REVISION_1, &descriptor, nullptr)) {
                SetFileSecurityW(path.c_str(), DACL_SECURITY_INFORMATION, descriptor);
                LocalFree(descriptor);
            }
            return true;
        }

        std::string serialize(const Record& record)
        {
            char buffer[512]{};
            std::snprintf(buffer, sizeof(buffer),
                "{\"tier\":\"%s\",\"token\":\"%s\",\"issued\":%llu,\"expires\":%llu,\"consumed\":%s}\n",
                record.tier.c_str(), record.token.c_str(), record.issued, record.expires,
                record.consumed ? "true" : "false");
            return buffer;
        }

        std::string json_string(const std::string& body, const char* key)
        {
            const std::string needle = std::string("\"") + key + "\":\"";
            const auto at = body.find(needle);
            if (at == std::string::npos) return {};
            const auto begin = at + needle.size();
            const auto end = body.find('"', begin);
            if (end == std::string::npos || end - begin > 128) return {};
            return body.substr(begin, end - begin);
        }

        unsigned long long json_number(const std::string& body, const char* key)
        {
            const std::string needle = std::string("\"") + key + "\":";
            const auto at = body.find(needle);
            if (at == std::string::npos) return 0;
            unsigned long long value = 0;
            for (auto i = at + needle.size(); i < body.size() && body[i] >= '0' && body[i] <= '9'; ++i)
                value = value * 10 + static_cast<unsigned long long>(body[i] - '0');
            return value;
        }

        bool json_bool(const std::string& body, const char* key)
        {
            const std::string needle = std::string("\"") + key + "\":true";
            return body.find(needle) != std::string::npos;
        }

        bool read_record(Record& out)
        {
            const std::wstring path = record_path();
            if (path.empty()) return false;
            HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) return false;
            char buffer[maxRecord + 1]{};
            DWORD read = 0;
            const bool ok = ReadFile(file, buffer, DWORD(maxRecord), &read, nullptr) != FALSE;
            CloseHandle(file);
            if (!ok || !read) return false;

            const std::string body(buffer, read);
            Record record;
            record.tier = json_string(body, "tier");
            record.token = json_string(body, "token");
            record.issued = json_number(body, "issued");
            record.expires = json_number(body, "expires");
            record.consumed = json_bool(body, "consumed");
            if (record.tier != "premium") record.tier = "locker";
            out = std::move(record);
            return true;
        }

        bool write_record(Record record)
        {
            const std::wstring dir = auth_dir();
            if (dir.empty() || !secure_dir(dir)) return false;
            std::string body = serialize(record);
            HANDLE file = CreateFileW(record_path().c_str(), GENERIC_WRITE, 0, nullptr,
                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) {
                SecureZeroMemory(body.data(), body.size());
                return false;
            }
            DWORD written = 0;
            const bool ok = WriteFile(file, body.data(), DWORD(body.size()), &written, nullptr) != FALSE;
            CloseHandle(file);
            SecureZeroMemory(body.data(), body.size());
            if (!record.token.empty()) SecureZeroMemory(record.token.data(), record.token.size());
            return ok && written == body.size();
        }

        void erase_record()
        {
            const std::wstring path = record_path();
            if (!path.empty()) DeleteFileW(path.c_str());
        }

        bool fresh(const Record& record, unsigned long long now)
        {
            if (!record.issued) return false;
            if (record.expires) return record.expires > now;
            return record.issued + fallbackTtl > now;
        }

        int emit_error(const char* stage, DWORD code)
        {
            std::printf("{\"status\":\"error\",\"stage\":\"%s\",\"code\":%lu}\n",
                stage, static_cast<unsigned long>(code));
            return 1;
        }

        int bad_usage()
        {
            std::puts("{\"status\":\"error\",\"stage\":\"usage\"}");
            return 1;
        }

        std::wstring arg(int argc, wchar_t** argv, const wchar_t* name)
        {
            for (int i = 3; i + 1 < argc; ++i)
                if (std::wstring(argv[i]) == name) return argv[i + 1];
            return {};
        }

#if !RBX_AUTH_OFF
        bool preflight(std::string_view text, license_gate::Config& config)
        {
            config = license_gate::ReadConfig(text);
            if (config.api.empty()) {
                std::puts("licence configuration missing - resource 103 was not compiled in");
                return false;
            }
            license_gate::VersionInfo info{};
            const DWORD checked = license_gate::CheckVersion(config, bewst::buildNumber, info);
            if (checked == license_gate::outdatedBuild) {
                std::printf("{\"status\":\"outdated\",\"minimum\":%lu}\n",
                    static_cast<unsigned long>(info.minimum));
                return false;
            }
            if (checked != ERROR_SUCCESS) {
                std::printf("{\"status\":\"error\",\"stage\":\"version\",\"code\":%lu}\n",
                    static_cast<unsigned long>(checked));
                return false;
            }
            return true;
        }

        // An active Premium credential skips the locker entirely, which is the
        // no-ads path for paid members.
        bool try_premium(const license_gate::Config& config)
        {
            std::string file;
            const auto state = license_gate::ReadPremiumFile(file);
            if (state != license_gate::PremiumFileState::Ready) return false;
            std::string session;
            const DWORD authorized = license_gate::AuthorizePremium(config, file, session);
            SecureZeroMemory(file.data(), file.size());
            if (authorized != ERROR_SUCCESS || session.empty()) return false;

            Record record;
            record.tier = "premium";
            record.token = session;
            record.issued = now_unix();
            record.expires = 0;
            const bool stored = write_record(record);
            SecureZeroMemory(session.data(), session.size());
            return stored;
        }
#endif
    }

    int Run(int argc, wchar_t** argv)
    {
        const std::wstring sub = argc >= 3 ? argv[2] : L"status";
        const std::wstring nonce = arg(argc, argv, L"--nonce");
        const std::wstring key = arg(argc, argv, L"--key");

        if (sub == L"status") {
            Record record;
            const bool have = read_record(record);
            const bool gated = !RBX_AUTH_OFF;
            const bool authorized = gated ? (have && fresh(record, now_unix())) : true;
            std::printf("{\"gated\":%s,\"build\":%lu,\"channel\":\"%ls\",\"authorized\":%s,"
                        "\"tier\":\"%s\",\"premium\":%s,\"consumed\":%s,\"expires\":%llu}\n",
                gated ? "true" : "false", static_cast<unsigned long>(bewst::buildNumber),
                bewst::releaseChannel, authorized ? "true" : "false",
                have ? record.tier.c_str() : "none",
                have && record.tier == "premium" ? "true" : "false",
                have && record.consumed ? "true" : "false",
                have ? record.expires : 0ull);
            return 0;
        }

        if (sub == L"logout") {
            erase_record();
            std::puts("{\"status\":\"ok\"}");
            return 0;
        }

        if (sub == L"consume") {
            const bool ok = consume_launch();
            std::printf("{\"status\":\"%s\"}\n", ok ? "ok" : "refused");
            return ok ? 0 : 1;
        }

#if RBX_AUTH_OFF
        std::puts("{\"status\":\"disabled\"}");
        return 0;
#else
        if (sub == L"begin") {
            const auto text = auth_gate::embedded_config();
            license_gate::Config config;
            if (!preflight(text, config)) return 1;
            if (try_premium(config)) {
                std::puts("{\"status\":\"premium\"}");
                return 0;
            }

            const std::string fresh_nonce = license_gate::NewNonce();
            if (fresh_nonce.empty()) return emit_error("nonce", ERROR_GEN_FAILURE);

            DWORD status = 0;
            const DWORD registered = license_gate::RegisterNonce(config, fresh_nonce, status);
            if (registered != ERROR_SUCCESS) return emit_error("register", registered);
            if (status == 426) {
                std::puts("{\"status\":\"outdated\"}");
                return 0;
            }
            if (status != 200) return emit_error("claim", status);

            const std::wstring url = license_flow::LaunchUrl(config, fresh_nonce);
            const auto opened = ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            std::string narrow;
            for (const wchar_t c : url) narrow.push_back(c < 128 ? static_cast<char>(c) : '?');
            std::printf("{\"status\":\"ok\",\"nonce\":\"%s\",\"url\":\"%s\",\"opened\":%s}\n",
                fresh_nonce.c_str(), narrow.c_str(),
                reinterpret_cast<INT_PTR>(opened) > 32 ? "true" : "false");
            return 0;
        }

        if (sub == L"poll") {
            if (!license_gate::ValidToken(nonce)) return bad_usage();
            const auto text = auth_gate::embedded_config();
            const auto config = license_gate::ReadConfig(text);
            if (config.api.empty()) return emit_error("config", ERROR_BAD_CONFIGURATION);

            std::string issued;
            DWORD status = 0;
            std::string ascii;
            ascii.reserve(nonce.size());
            for (const wchar_t c : nonce) ascii.push_back(static_cast<char>(c));
            const auto result = license_gate::PollClaim(config, ascii, issued, status);
            switch (result) {
            case license_gate::ClaimResult::Ready:
                std::printf("{\"status\":\"ready\",\"key\":\"%s\"}\n", issued.c_str());
                return 0;
            case license_gate::ClaimResult::Pending:
            case license_gate::ClaimResult::Retry:
                std::puts("{\"status\":\"pending\"}");
                return 0;
            case license_gate::ClaimResult::Outdated:
                std::puts("{\"status\":\"outdated\"}");
                return 0;
            default:
                std::puts("{\"status\":\"failed\"}");
                return 0;
            }
        }

        if (sub == L"redeem") {
            if (!license_gate::ValidToken(key)) return bad_usage();
            const auto text = auth_gate::embedded_config();
            std::string session;
            DWORD expires = 0;
            const DWORD authorized = license_gate::RedeemSessionEx(text, key, session, expires);
            if (authorized == license_gate::rejectedKey) {
                std::puts("{\"status\":\"rejected\"}");
                return 0;
            }
            if (authorized != ERROR_SUCCESS || session.empty())
                return emit_error("redeem", authorized ? authorized : ERROR_INVALID_DATA);

            Record record;
            record.tier = "locker";
            record.token = session;
            record.issued = now_unix();
            record.expires = expires;
            const bool stored = write_record(record);
            SecureZeroMemory(session.data(), session.size());
            if (!stored) return emit_error("store", GetLastError());
            std::printf("{\"status\":\"ok\",\"expires\":%llu}\n", record.expires);
            return 0;
        }

        if (sub == L"premium") {
            const auto text = auth_gate::embedded_config();
            const auto config = license_gate::ReadConfig(text);
            if (config.api.empty()) return emit_error("config", ERROR_BAD_CONFIGURATION);

            std::string file;
            const auto state = license_gate::ReadPremiumFile(file);
            if (state == license_gate::PremiumFileState::Missing) {
                std::puts("{\"status\":\"missing\"}");
                return 0;
            }
            if (state == license_gate::PremiumFileState::Invalid) {
                std::puts("{\"status\":\"invalid\"}");
                return 0;
            }

            std::string session;
            const DWORD authorized = license_gate::AuthorizePremium(config, file, session);
            SecureZeroMemory(file.data(), file.size());
            if (authorized == license_gate::rejectedKey) {
                std::puts("{\"status\":\"refused\"}");
                return 0;
            }
            if (authorized != ERROR_SUCCESS || session.empty())
                return emit_error("premium", authorized ? authorized : ERROR_INVALID_DATA);

            Record record;
            record.tier = "premium";
            record.token = session;
            record.issued = now_unix();
            const bool stored = write_record(record);
            SecureZeroMemory(session.data(), session.size());
            if (!stored) return emit_error("store", GetLastError());
            std::puts("{\"status\":\"ok\"}");
            return 0;
        }

        if (sub == L"login") {
            const auto text = auth_gate::embedded_config();
            license_gate::Config config;
            if (!preflight(text, config)) return 1;
            if (try_premium(config)) {
                std::puts("Premium access verified.");
                return 0;
            }

            DWORD expires = 0;
            const DWORD authorized = license_prompt::login(config, config.locker,
                [text, &expires](wchar_t* key_text) {
                    std::string session;
                    const DWORD result = license_gate::RedeemSessionEx(text, key_text, session, expires);
                    if (result == ERROR_SUCCESS && !session.empty()) {
                        Record record;
                        record.tier = "locker";
                        record.token = session;
                        record.issued = now_unix();
                        record.expires = expires;
                        write_record(record);
                    }
                    SecureZeroMemory(session.data(), session.size());
                    return result;
                });

            if (authorized != ERROR_SUCCESS) {
                std::puts("licence check failed");
                return 1;
            }
            std::puts("licence accepted");
            return 0;
        }

        return bad_usage();
#endif
    }

    bool ensure_authorized()
    {
        if (RBX_AUTH_OFF) return true;

        Record record;
        if (read_record(record) && fresh(record, now_unix())) return true;
        erase_record();

        const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
        DWORD mode = 0;
        const bool interactive = input && input != INVALID_HANDLE_VALUE && GetConsoleMode(input, &mode);
        if (!interactive) {
            std::puts("{\"status\":\"unlock_required\"}");
            return false;
        }

        std::puts("bewst.me needs an unlock before this command.");
        wchar_t* login_argv[] = {
            const_cast<wchar_t*>(L"rbx-exec"),
            const_cast<wchar_t*>(L"auth"),
            const_cast<wchar_t*>(L"login"),
        };
        return Run(3, login_argv) == 0;
    }

    bool consume_launch()
    {
        if (RBX_AUTH_OFF) return true;

        Record record;
        if (!read_record(record)) {
            std::puts("[-] no launch record - run 'rbx-exec auth login' first");
            return false;
        }
        if (record.consumed) return true;
        if (record.token.empty()) {
            std::puts("[-] launch record has no session token - unlock again");
            erase_record();
            return false;
        }

        if (!auth_gate::consume_session(record.token)) {
            std::puts("[-] launch session refused by the server - unlock again");
            erase_record();
            return false;
        }

        record.consumed = true;
        SecureZeroMemory(record.token.data(), record.token.size());
        record.token.clear();
        write_record(record);
        std::puts("[+] launch session consumed");
        return true;
    }
}
