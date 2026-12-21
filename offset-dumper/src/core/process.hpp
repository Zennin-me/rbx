#pragma once

#include "pe.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rbx {

struct ModuleInfo {
    std::wstring name;
    std::string path;
    uint64_t base = 0;
    uint32_t size = 0;
};

struct DumpStats {
    uint32_t direct = 0;
    uint32_t unprotected = 0;
    uint32_t failed = 0;
    uint32_t uncommitted = 0;
    uint32_t total() const { return direct + unprotected + failed; }
};

uint32_t find_process_id(const std::wstring& exe_name);

// Extracts "version-xxxxxxxxxxxxxxxx" from a path, if present.
std::optional<std::string> version_hash_from_path(const std::string& path);

class Process {
public:
    Process() = default;
    ~Process();
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    bool open(uint32_t pid);
    bool open_by_name(const std::wstring& exe_name, uint32_t* out_pid = nullptr);
    void close();
    bool valid() const { return handle_ != nullptr; }
    uint32_t pid() const { return pid_; }
    HANDLE handle() const { return handle_; }

    std::vector<ModuleInfo> enumerate_modules() const;
    std::optional<ModuleInfo> find_module(const std::wstring& name) const;
    std::optional<ModuleInfo> main_module() const;

    bool read(uint64_t address, void* buffer, size_t size) const;
    bool write(uint64_t address, const void* buffer, size_t size) const;
    template <typename T>
    bool read_value(uint64_t address, T& out) const {
        return read(address, &out, sizeof(T));
    }
    template <typename T>
    T read_or(uint64_t address, T fallback = T{}) const {
        T v{};
        if (read(address, &v, sizeof(T))) return v;
        return fallback;
    }
    bool read_cstring(uint64_t address, std::string& out, size_t max_len = 160) const;
    bool is_canonical_user_ptr(uint64_t p) const {
        return p >= 0x10000ULL && p < 0x7FFFFFFFFFFFULL;
    }

    // Dumps a module image to a flat, RVA-indexed buffer (bytes[RVA]).
    bool dump_module_flat(const ModuleInfo& mod, std::vector<uint8_t>& out, DumpStats* stats = nullptr) const;
    // Reads a range of target memory, using protection changes only if a plain read fails.
    bool read_memory_with_fallback(uint64_t address, void* buffer, size_t size) const;

    // Resolves the Hyperion KiUserExceptionDispatcher target RVA inside RobloxPlayerBeta.dll.
    std::optional<uint32_t> resolve_kued_handler_rva(const ModuleInfo& dll_mod) const;

private:
    bool protect_once(uint64_t address, size_t size, uint32_t new_protect, uint32_t& old_protect) const;

    HANDLE handle_ = nullptr;
    uint32_t pid_ = 0;
};

bool write_flat_pe_file(const std::string& path, const std::vector<uint8_t>& flat_image);

}  // namespace rbx
