#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "LicenseGate.hpp"
#include "Version.hpp"
#include <winhttp.h>
#include <roapi.h>
#include <bcrypt.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <array>
#include <charconv>
#include <utility>
#include <algorithm>

#pragma comment(lib, "Winhttp.lib")
#pragma comment(lib, "WindowsApp.lib")
#pragma comment(lib, "Bcrypt.lib")

namespace license_gate
{
    namespace
    {
        constexpr size_t maxResponse = 8192;

        struct InternetHandle
        {
            HINTERNET value;
            explicit InternetHandle(HINTERNET handle) : value(handle) {}
            ~InternetHandle() { if (value) WinHttpCloseHandle(value); }
            InternetHandle(const InternetHandle&) = delete;
            InternetHandle& operator=(const InternetHandle&) = delete;
        };

        struct Target
        {
            std::wstring host;
            INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
            std::wstring path;
        };

        // Accepts only absolute https URLs. The path part, including any query,
        // is kept verbatim so callers can append a nonce safely.
        bool SplitUrl(std::wstring_view url, Target& target)
        {
            constexpr std::wstring_view scheme = L"https://";
            if (url.substr(0, scheme.size()) != scheme) return false;
            url.remove_prefix(scheme.size());
            const auto end = url.find_first_of(L"/?#");
            if (end == 0) return false;
            const auto authority = url.substr(0, end);
            if (authority.empty() || authority.size() > 253) return false;
            if (authority.find(L'@') != authority.npos) return false;

            auto host = authority;
            const auto colon = authority.find(L':');
            if (colon != authority.npos)
            {
                host = authority.substr(0, colon);
                unsigned port = 0;
                const auto digits = authority.substr(colon + 1);
                std::string narrow;
                narrow.reserve(digits.size());
                for (const wchar_t c : digits) narrow.push_back(char(c));
                const auto parsed = std::from_chars(narrow.data(), narrow.data() + narrow.size(), port);
                if (digits.empty() || parsed.ec != std::errc{} ||
                    parsed.ptr != narrow.data() + narrow.size() ||
                    !port || port > 65535)
                    return false;
                target.port = INTERNET_PORT(port);
            }
            for (const wchar_t c : host)
            {
                const bool allowed = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                    (c >= L'0' && c <= L'9') || c == L'-' || c == L'.';
                if (!allowed) return false;
            }
            if (host.front() == L'.' || host.back() == L'.' || host.find(L'.') == host.npos)
                return false;

            target.host = std::wstring(host);
            target.path = end == url.npos ? L"/" : std::wstring(url.substr(end));
            return true;
        }

        DWORD http(const std::wstring& url, const wchar_t* method, const std::string& body,
            DWORD& status, std::string& response)
        {
            status = 0;
            response.clear();
            Target target;
            if (!SplitUrl(url, target)) return ERROR_BAD_CONFIGURATION;

            InternetHandle session(WinHttpOpen(L"bewst.me", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
            if (!session.value || !WinHttpSetTimeouts(session.value, 5000, 5000, 5000, 5000))
                return ERROR_SERVICE_NOT_ACTIVE;
            InternetHandle connection(WinHttpConnect(session.value, target.host.c_str(),
                target.port, 0));
            if (!connection.value) return ERROR_SERVICE_NOT_ACTIVE;
            InternetHandle handle(WinHttpOpenRequest(connection.value, method, target.path.c_str(),
                nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
            if (!handle.value) return ERROR_SERVICE_NOT_ACTIVE;

            DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
            if (!WinHttpSetOption(handle.value, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof disabled))
                return ERROR_SERVICE_NOT_ACTIVE;
            const wchar_t* headers = body.empty() ? L"Cache-Control: no-cache, no-store\r\n"
                : L"Cache-Control: no-cache, no-store\r\nContent-Type: application/json\r\n";
            if (!WinHttpSendRequest(handle.value, headers, DWORD(-1),
                    body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()),
                    DWORD(body.size()), DWORD(body.size()), 0) ||
                !WinHttpReceiveResponse(handle.value, nullptr))
                return ERROR_SERVICE_NOT_ACTIVE;

            DWORD size = sizeof status;
            if (!WinHttpQueryHeaders(handle.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
                return ERROR_SERVICE_NOT_ACTIVE;

            std::array<char, maxResponse + 1> buffer{};
            DWORD used = 0;
            while (used < maxResponse)
            {
                DWORD read = 0;
                if (!WinHttpReadData(handle.value, buffer.data() + used, DWORD(maxResponse - used), &read))
                    return ERROR_SERVICE_NOT_ACTIVE;
                if (!read) break;
                used += read;
            }
            if (used > maxResponse) return ERROR_INVALID_DATA;
            response.assign(buffer.data(), used);
            return ERROR_SUCCESS;
        }

        // Serializes access to the WinRT JSON parser for the duration of a parse.
        template <typename Parse>
        bool with_json(std::string_view body, Parse parse)
        {
            using namespace winrt::Windows::Data::Json;
            if (body.empty() || body.size() > maxResponse) return false;
            const HRESULT apartment = RoInitialize(RO_INIT_MULTITHREADED);
            if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE) return false;
            struct Guard
            {
                HRESULT result;
                ~Guard() { if (SUCCEEDED(result)) RoUninitialize(); }
            } guard{apartment};
            try
            {
                const auto factory = winrt::try_get_activation_factory<JsonObject, IJsonObjectStatics>();
                JsonObject object{nullptr};
                if (!factory || !factory.TryParse(winrt::to_hstring(body), object)) return false;
                return parse(object);
            }
            catch (const winrt::hresult_error&)
            {
                return false;
            }
        }

        std::wstring optional_string(const winrt::Windows::Data::Json::JsonObject& object,
            const wchar_t* name)
        {
            using namespace winrt::Windows::Data::Json;
            try
            {
                const auto value = object.GetNamedValue(winrt::hstring(name));
                if (value.ValueType() != JsonValueType::String) return {};
                return std::wstring(value.GetString());
            }
            catch (const winrt::hresult_error&)
            {
                return {};
            }
        }

        // Numeric JSON members arrive as doubles; versions are plain integers,
        // so anything fractional or out of range is rejected rather than rounded.
        bool optional_number(const winrt::Windows::Data::Json::JsonObject& object,
            const wchar_t* name, DWORD& value)
        {
            using namespace winrt::Windows::Data::Json;
            try
            {
                const auto member = object.GetNamedValue(winrt::hstring(name));
                if (member.ValueType() != JsonValueType::Number) return false;
                const double number = member.GetNumber();
                if (!(number >= 1.0) || number > 4294967295.0) return false;
                if (number != static_cast<double>(DWORD(number))) return false;
                value = DWORD(number);
                return true;
            }
            catch (const winrt::hresult_error&)
            {
                return false;
            }
        }

        // `expires` is a unix stamp; the same integer rules as optional_number.
        bool parse_expiry(std::string_view body, DWORD& expires)
        {
            return with_json(body, [&](const winrt::Windows::Data::Json::JsonObject& object) {
                return optional_number(object, L"expires", expires);
            });
        }
    }

    static std::string_view Trim(std::string_view value)
    {
        constexpr std::string_view whitespace = " \t\r\n";
        const auto first = value.find_first_not_of(whitespace);
        if (first == value.npos) return {};
        return value.substr(first, value.find_last_not_of(whitespace) - first + 1);
    }

    Config ReadConfig(std::string_view text)
    {
        if (text.substr(0, 3) == "\xef\xbb\xbf") text.remove_prefix(3);

        std::array<std::string_view, 2> lines{};
        size_t count = 0;
        while (!text.empty() && count < lines.size())
        {
            const auto separator = text.find('\n');
            lines[count++] = Trim(text.substr(0, separator));
            if (separator == text.npos) text = {};
            else text.remove_prefix(separator + 1);
        }
        if (count != lines.size()) return {};
        if (!text.empty()) return {};

        const auto& locker = lines[0];
        const auto& api = lines[1];
        if (locker.empty() || api.empty() || locker.size() > 512 || api.size() > 512) return {};
        const auto printable = [](std::string_view value)
        {
            for (const char c : value)
                if (c < 0x21 || c > 0x7e) return false;
            return true;
        };
        if (!printable(locker) || !printable(api)) return {};
        if (locker.back() == '/' || api.back() == '/') return {};

        std::wstring wideLocker(locker.begin(), locker.end());
        std::wstring wideApi(api.begin(), api.end());
        Target ignored;
        if (!SplitUrl(wideLocker, ignored)) return {};
        if (!SplitUrl(wideApi, ignored)) return {};
        return {std::move(wideLocker), std::move(wideApi)};
    }

    bool ValidToken(std::wstring_view key)
    {
        if (key.size() != 32) return false;
        for (const wchar_t c : key)
            if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'))) return false;
        return true;
    }

    std::string NewNonce()
    {
        std::array<unsigned char, 16> bytes{};
        if (BCryptGenRandom(nullptr, bytes.data(), DWORD(bytes.size()),
            BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
            return {};
        static constexpr char digits[] = "0123456789abcdef";
        std::string hex;
        hex.reserve(bytes.size() * 2);
        for (const unsigned char byte : bytes)
        {
            hex.push_back(digits[byte >> 4]);
            hex.push_back(digits[byte & 0xf]);
        }
        SecureZeroMemory(bytes.data(), bytes.size());
        return hex;
    }

    ClaimResult ParseClaim(std::string_view body, std::string& key)
    {
        key.clear();
        ClaimResult result = ClaimResult::Failed;
        const bool parsed = with_json(body, [&](const winrt::Windows::Data::Json::JsonObject& object) {
            const auto status = optional_string(object, L"status");
            if (status == L"ready")
            {
                const auto issued = optional_string(object, L"key");
                if (!ValidToken(issued)) return false;
                key.clear();
                key.reserve(issued.size());
                for (const wchar_t c : issued) key.push_back(static_cast<char>(c));
                result = ClaimResult::Ready;
            }
            else if (status == L"pending") result = ClaimResult::Pending;
            else if (status == L"failed") result = ClaimResult::Failed;
            else return false;
            return true;
        });
        if (!parsed) return ClaimResult::Failed;
        return result;
    }

    bool ParseRedeem(std::string_view body)
    {
        return with_json(body, [](const winrt::Windows::Data::Json::JsonObject& object) {
            const auto status = optional_string(object, L"status");
            return status == L"ok";
        });
    }

    // 256-bit session token, lowercase hex, as minted by redeem.
    static bool ValidSession(std::string_view token)
    {
        if (token.size() != 64) return false;
        for (const char c : token)
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        return true;
    }

    bool ParseSession(std::string_view body, std::string& token)
    {
        token.clear();
        std::string parsed;
        const bool ok = with_json(body, [&](const winrt::Windows::Data::Json::JsonObject& object) {
            if (optional_string(object, L"status") != L"ok") return false;
            const auto issued = optional_string(object, L"session");
            parsed.clear();
            parsed.reserve(issued.size());
            for (const wchar_t c : issued) parsed.push_back(static_cast<char>(c));
            if (!ValidSession(parsed)) return false;
            return true;
        });
        if (!ok) return false;
        token = std::move(parsed);
        return true;
    }

    bool ParseVersion(std::string_view body, VersionInfo& info)
    {
        VersionInfo parsed;
        const bool ok = with_json(body, [&](const winrt::Windows::Data::Json::JsonObject& object) {
            if (optional_string(object, L"status") != L"ok") return false;
            if (!optional_number(object, L"latest", parsed.latest)) return false;
            if (!optional_number(object, L"minimum", parsed.minimum)) return false;
            if (parsed.minimum > parsed.latest) return false;
            parsed.download = optional_string(object, L"download");
            // The original endpoint served only 3.6 and omitted this field.
            parsed.channel = object.HasKey(L"channel")
                ? optional_string(object, L"channel") : L"3.6";
            return true;
        });
        if (!ok) return false;
        info = std::move(parsed);
        return true;
    }

    DWORD CheckVersion(const Config& config, DWORD build, VersionInfo& info)
    {
        info = {};
        if (config.api.empty()) return ERROR_BAD_CONFIGURATION;

        std::wstring url = config.api + L"/api/lootlabs/version?build="
            + std::to_wstring(build) + L"&channel=" + bewst::releaseChannel;
        DWORD status = 0;
        std::string response;
        const DWORD sent = http(url, L"GET", {}, status, response);
        if (sent != ERROR_SUCCESS) return sent;
        if (status != 200 || !ParseVersion(response, info) || info.channel != bewst::releaseChannel)
            return ERROR_SERVICE_NOT_ACTIVE;
        return build < info.minimum ? outdatedBuild : ERROR_SUCCESS;
    }

    ClaimResult PollClaim(const Config& config, std::string_view nonce,
        std::string& key, DWORD& status)
    {
        key.clear();
        std::wstring url = config.api + L"/api/lootlabs/claim?nonce=";
        for (const char c : nonce) url.push_back(static_cast<wchar_t>(c));
        url += L"&build=" + std::to_wstring(bewst::buildNumber)
            + L"&channel=" + bewst::releaseChannel;
        std::string response;
        if (http(url, L"GET", {}, status, response) != ERROR_SUCCESS) return ClaimResult::Retry;
        if (status == 404 || status == 409 || status == 410) return ClaimResult::Failed;
        if (status == 426) return ClaimResult::Outdated;
        if (status != 200) return ClaimResult::Retry;
        return ParseClaim(response, key);
    }

    DWORD RegisterNonce(const Config& config, std::string_view nonce, DWORD& status)
    {
        status = 0;
        std::wstring url = config.api + L"/api/lootlabs/claim?nonce=";
        for (const char c : nonce) url.push_back(static_cast<wchar_t>(c));
        url += L"&build=" + std::to_wstring(bewst::buildNumber)
            + L"&channel=" + bewst::releaseChannel;
        std::string response;
        return http(url, L"GET", {}, status, response);
    }

    namespace
    {
        DWORD redeem(std::string_view configText, std::wstring_view key, std::string* session,
            DWORD* expires)
        {
            if (!ValidToken(key)) return rejectedKey;
            const auto config = ReadConfig(configText);
            if (config.api.empty()) return ERROR_BAD_CONFIGURATION;

            std::string body = "{\"key\":\"";
            for (const wchar_t c : key) body.push_back(static_cast<char>(c));
            body += "\"}";
            DWORD status = 0;
            std::string response;
            const DWORD sent = http(config.api + L"/api/lootlabs/redeem", L"POST", body, status, response);
            SecureZeroMemory(body.data(), body.size());
            if (sent != ERROR_SUCCESS) return sent;
            if (status == 403 || status == 410) return rejectedKey;
            if (status != 200) return ERROR_SERVICE_NOT_ACTIVE;
            if (!session) return ParseRedeem(response) ? ERROR_SUCCESS : ERROR_SERVICE_NOT_ACTIVE;

            std::string token;
            if (!ParseSession(response, token)) return ERROR_SERVICE_NOT_ACTIVE;
            *session = std::move(token);

            if (expires)
            {
                DWORD stamp = 0;
                *expires = parse_expiry(response, stamp) ? stamp : 0;
            }
            return ERROR_SUCCESS;
        }
    }

    DWORD RedeemKey(std::string_view configText, std::wstring_view key)
    {
        return redeem(configText, key, nullptr, nullptr);
    }

    DWORD RedeemSession(std::string_view configText, std::wstring_view key, std::string& token)
    {
        token.clear();
        DWORD ignored = 0;
        return redeem(configText, key, &token, &ignored);
    }

    DWORD RedeemSessionEx(std::string_view configText, std::wstring_view key,
        std::string& token, DWORD& expires)
    {
        token.clear();
        expires = 0;
        return redeem(configText, key, &token, &expires);
    }

    DWORD VerifySession(std::string_view configText, std::string_view token)
    {
        const bool premium = token.size() == 67 && token.substr(0, 3) == "p1.";
        if (!ValidSession(premium ? token.substr(3) : token)) return rejectedKey;
        const auto config = ReadConfig(configText);
        if (config.api.empty()) return ERROR_BAD_CONFIGURATION;

        std::string body = "{\"session\":\"";
        body.append(token);
        body += "\"}";
        DWORD status = 0;
        std::string response;
        const DWORD sent = http(config.api + (premium ? L"/api/premium/session" : L"/api/lootlabs/session"),
            L"POST", body, status, response);
        SecureZeroMemory(body.data(), body.size());
        if (sent != ERROR_SUCCESS) return sent;
        if (status == 403 || status == 410) return rejectedKey;
        if (status != 200 || !ParseRedeem(response)) return ERROR_SERVICE_NOT_ACTIVE;
        return ERROR_SUCCESS;
    }

    PremiumFileState ReadPremiumFile(std::string& file)
    {
        file.clear();
        std::array<wchar_t, 32768> path{};
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
        if (!length || length >= path.size()) return PremiumFileState::Invalid;
        std::wstring name(path.data(), length);
        const auto slash = name.find_last_of(L"\\/");
        if (slash == name.npos) return PremiumFileState::Invalid;
        name.resize(slash + 1);
        name += L"bewst-premium.auth";
        HANDLE source = CreateFileW(name.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (source == INVALID_HANDLE_VALUE)
            return GetLastError() == ERROR_FILE_NOT_FOUND ? PremiumFileState::Missing : PremiumFileState::Invalid;
        struct CloseFile { HANDLE value; ~CloseFile() { CloseHandle(value); } } close{source};
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(source, &size) || size.QuadPart < 47 || size.QuadPart > 600)
            return PremiumFileState::Invalid;
        file.resize(size_t(size.QuadPart));
        DWORD read = 0;
        if (!ReadFile(source, file.data(), DWORD(file.size()), &read, nullptr) || read != file.size()) {
            file.clear();
            return PremiumFileState::Invalid;
        }
        if (file.compare(0, 6, "BWST1\n") != 0 || file.back() != '\n')
            return PremiumFileState::Invalid;
        const auto cipher = std::string_view(file).substr(6, file.size() - 7);
        if (cipher.size() < 40 || cipher.size() > 512 ||
            !std::all_of(cipher.begin(), cipher.end(), [](char c) {
                return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9') || c == '+' || c == '/' || c == '=';
            })) return PremiumFileState::Invalid;
        return PremiumFileState::Ready;
    }

    DWORD AuthorizePremium(const Config& config, std::string_view file, std::string& session)
    {
        session.clear();
        if (config.api.empty() || file.size() < 48 || file.substr(0, 6) != "BWST1\n" ||
            file.back() != '\n') return ERROR_BAD_CONFIGURATION;
        std::string body = "{\"credential\":\"BWST1\\n";
        body.append(file.substr(6, file.size() - 7));
        body += "\\n\"}";
        DWORD status = 0;
        std::string response;
        const DWORD sent = http(config.api + L"/api/premium/authorize", L"POST", body, status, response);
        SecureZeroMemory(body.data(), body.size());
        if (sent != ERROR_SUCCESS) return sent;
        if (status == 403 || status == 410) return rejectedKey;
        if (status != 200) return ERROR_SERVICE_NOT_ACTIVE;
        std::string parsed;
        const bool ok = with_json(response, [&](const winrt::Windows::Data::Json::JsonObject& object) {
            if (optional_string(object, L"status") != L"ok") return false;
            const auto value = optional_string(object, L"session");
            parsed.clear();
            for (const wchar_t c : value) {
                if (c > 127) return false;
                parsed.push_back(char(c));
            }
            return parsed.size() == 67 && parsed.substr(0, 3) == "p1." &&
                ValidSession(std::string_view(parsed).substr(3));
        });
        if (!ok) return ERROR_SERVICE_NOT_ACTIVE;
        session = std::move(parsed);
        return ERROR_SUCCESS;
    }
}
