#include "filesystem.hpp"
#include <shlobj.h>
#include <algorithm>
#include <atomic>
#include <cwctype>
#include <mutex>
#include <vector>

namespace {

std::wstring LocalAppDataPath() {
    static std::wstring cached;
    static std::once_flag once;
    std::call_once(once, [] {
        wchar_t buf[MAX_PATH] = {};
        HRESULT hr = SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA | CSIDL_FLAG_CREATE, nullptr, 0, buf);
        if (SUCCEEDED(hr) && buf[0]) {
            cached = buf;
            return;
        }
        wchar_t tmp[MAX_PATH] = {};
        DWORD n = GetTempPathW(MAX_PATH, tmp);
        if (n > 0 && n < MAX_PATH) cached.assign(tmp, n);
    });
    return cached;
}

std::filesystem::path RootDir() {
    return std::filesystem::path(LocalAppDataPath()) / L"bewst.me";
}

void EnsureDir(const std::filesystem::path& p) {
    std::error_code ec;
    std::filesystem::create_directories(p, ec);
}

std::wstring LowerCopy(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
    return s;
}

bool IsReservedDeviceName(const std::wstring& component) {
    size_t dot = component.find(L'.');
    std::wstring base = dot == std::wstring::npos ? component : component.substr(0, dot);
    while (!base.empty() && (base.back() == L' ' || base.back() == L'.')) base.pop_back();
    if (base.empty()) return false;
    std::wstring up = base;
    std::transform(up.begin(), up.end(), up.begin(), [](wchar_t c) { return (wchar_t)towupper(c); });
    if (up == L"CON" || up == L"PRN" || up == L"AUX" || up == L"NUL") return true;
    if (up.size() == 4 && (up.rfind(L"COM", 0) == 0 || up.rfind(L"LPT", 0) == 0)) {
        wchar_t d = up[3];
        if (d >= L'1' && d <= L'9') return true;
    }
    return false;
}

bool HasReparsePointBelow(const std::filesystem::path& root, const std::wstring& rel) {
    if (rel.empty()) return false;
    std::filesystem::path cur = root;
    size_t start = 0;
    while (start <= rel.size()) {
        size_t pos = rel.find(L'\\', start);
        if (pos == std::wstring::npos) pos = rel.size();
        if (pos > start) {
            cur /= rel.substr(start, pos - start);
            DWORD attr = GetFileAttributesW(cur.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
        }
        if (pos == rel.size()) break;
        start = pos + 1;
    }
    return false;
}

} // namespace

std::filesystem::path DataDir() { return RootDir(); }
std::filesystem::path WorkspaceDir() { return DataDir() / L"workspace"; }
std::filesystem::path AutoExecDir() { return DataDir() / L"autoexec"; }
std::filesystem::path ScriptsDir() { return DataDir() / L"scripts"; }
std::filesystem::path ProfilesDir() { return DataDir() / L"profiles"; }
std::filesystem::path LogsDir() { return DataDir() / L"logs"; }
std::filesystem::path DumpsDir() { return DataDir() / L"dumps"; }
std::filesystem::path AssetsDir() { return DataDir() / L"assets"; }
std::filesystem::path QueueFilePath() { return DataDir() / L"teleport_queue.txt"; }
std::filesystem::path LogFilePath() { return LogsDir() / L"executor.log"; }

void EnsureRuntimeLayout() {
    EnsureDir(DataDir());
    EnsureDir(WorkspaceDir());
    EnsureDir(AutoExecDir());
    EnsureDir(ScriptsDir());
    EnsureDir(ProfilesDir());
    EnsureDir(LogsDir());
    EnsureDir(DumpsDir());
    EnsureDir(AssetsDir());
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

bool NormalizeRelativePath(const std::string& in, std::wstring& relOut) {
    relOut.clear();
    if (in.empty() || in.find('\0') != std::string::npos) return false;
    std::wstring w = Utf8ToWide(in);
    if (w.empty()) return false;
    if (w[0] == L'/' || w[0] == L'\\') return false;
    std::vector<std::wstring> parts;
    size_t start = 0;
    while (start <= w.size()) {
        size_t pos = w.find_first_of(L"/\\", start);
        if (pos == std::wstring::npos) pos = w.size();
        std::wstring comp = w.substr(start, pos - start);
        start = pos + 1;
        if (comp.empty() || comp == L".") {
            if (pos == w.size()) break;
            continue;
        }
        if (comp == L"..") {
            if (parts.empty()) return false;
            parts.pop_back();
            if (pos == w.size()) break;
            continue;
        }
        for (wchar_t c : comp) {
            if (c < 0x20) return false;
            if (c == L':' || c == L'<' || c == L'>' || c == L'"' || c == L'|' || c == L'?' || c == L'*')
                return false;
        }
        if (comp.back() == L'.' || comp.back() == L' ') return false;
        if (IsReservedDeviceName(comp)) return false;
        parts.push_back(comp);
        if (pos == w.size()) break;
    }
    if (parts.empty()) return true; // normalized to sandbox root
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) relOut.push_back(L'\\');
        relOut += parts[i];
    }
    return true;
}

bool IsPathInside(const std::filesystem::path& root, const std::filesystem::path& candidate) {
    std::wstring r = LowerCopy(root.lexically_normal().wstring());
    std::wstring c = LowerCopy(candidate.lexically_normal().wstring());
    while (!r.empty() && (r.back() == L'\\' || r.back() == L'/')) r.pop_back();
    if (r.empty() || c.size() < r.size()) return false;
    if (c.compare(0, r.size(), r) != 0) return false;
    return c.size() == r.size() || c[r.size()] == L'\\' || c[r.size()] == L'/';
}

bool ResolvePathIn(const std::filesystem::path& sandboxRoot, const std::string& in,
                   std::filesystem::path& out) {
    if (in.empty() || in.find('\0') != std::string::npos) return false;
    std::wstring rel;
    if (!NormalizeRelativePath(in, rel)) return false;
    std::error_code ec;
    std::filesystem::path rootAbs = std::filesystem::absolute(sandboxRoot, ec);
    if (ec) return false;
    std::filesystem::path rootCanon = std::filesystem::weakly_canonical(rootAbs, ec);
    if (ec) rootCanon = rootAbs.lexically_normal();
    if (HasReparsePointBelow(rootCanon, rel)) return false;
    std::filesystem::path full = rel.empty() ? rootCanon : rootCanon / std::filesystem::path(rel);
    std::filesystem::path canon = std::filesystem::weakly_canonical(full, ec);
    if (ec) canon = full.lexically_normal();
    if (!IsPathInside(rootCanon, canon)) return false;
    out = canon;
    return true;
}

bool ResolvePath(const std::string& in, std::filesystem::path& out) {
    return ResolvePathIn(WorkspaceDir(), in, out);
}

bool ReadFileAll(const std::filesystem::path& p, std::string& out, std::string& err,
                 size_t maxBytes) {
    out.clear();
    err.clear();
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = "file not found";
        return false;
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || (uint64_t)sz.QuadPart > (uint64_t)maxBytes) {
        CloseHandle(h);
        err = "file is too large";
        return false;
    }
    out.resize((size_t)sz.QuadPart);
    size_t off = 0;
    bool ok = true;
    while (off < out.size()) {
        DWORD want = (DWORD)std::min<size_t>(out.size() - off, 1u << 30);
        DWORD got = 0;
        if (!ReadFile(h, out.data() + off, want, &got, nullptr) || got == 0) {
            ok = false;
            break;
        }
        off += got;
    }
    CloseHandle(h);
    if (!ok || off != out.size()) {
        out.clear();
        err = "read failed";
        return false;
    }
    return true;
}

bool WriteFileAtomic(const std::filesystem::path& p, const std::string& data, std::string& err) {
    err.clear();
    std::error_code ec;
    std::filesystem::path parent = p.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            err = "cannot create directory";
            return false;
        }
    }
    static std::atomic<uint64_t> seq{0};
    wchar_t suffix[96] = {};
    swprintf_s(suffix, L".%lu.%llu.tmp", (unsigned long)GetCurrentProcessId(),
               (unsigned long long)seq.fetch_add(1));
    std::filesystem::path tmp = p;
    tmp += suffix;
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = "cannot create file";
        return false;
    }
    bool ok = true;
    size_t off = 0;
    while (off < data.size()) {
        DWORD want = (DWORD)std::min<size_t>(data.size() - off, 1u << 30);
        DWORD wrote = 0;
        if (!WriteFile(h, data.data() + off, want, &wrote, nullptr) || wrote != want) {
            ok = false;
            break;
        }
        off += wrote;
    }
    if (ok && !FlushFileBuffers(h)) ok = false;
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(tmp.c_str());
        err = "write failed";
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DWORD code = GetLastError();
        DeleteFileW(tmp.c_str());
        err = "replace failed (" + std::to_string(code) + ")";
        return false;
    }
    return true;
}
