#pragma once
#include <Windows.h>
#include <filesystem>
#include <string>

// Canonical bewst.me data layout under %LOCALAPPDATA%\bewst.me.
std::filesystem::path DataDir();
std::filesystem::path WorkspaceDir();
std::filesystem::path AutoExecDir();
std::filesystem::path ScriptsDir();
std::filesystem::path ProfilesDir();
std::filesystem::path LogsDir();
std::filesystem::path DumpsDir();
std::filesystem::path AssetsDir();
std::filesystem::path QueueFilePath();
std::filesystem::path LogFilePath();

// Creates the standard runtime directory layout. Never deletes or overwrites
// user files; safe to call on every attach and in DllMain.
void EnsureRuntimeLayout();

std::wstring Utf8ToWide(const std::string& s);
std::string WideToUtf8(const std::wstring& w);

// Normalizes a UTF-8 path argument and resolves it inside a sandbox root.
// Rejects absolute/drive/UNC paths, traversal outside the root, reserved DOS
// device names, invalid characters, and reparse-point (symlink/junction)
// traversal inside the sandbox.
bool NormalizeRelativePath(const std::string& in, std::wstring& relOut);
bool ResolvePathIn(const std::filesystem::path& sandboxRoot, const std::string& in,
                   std::filesystem::path& out);
bool ResolvePath(const std::string& in, std::filesystem::path& out);
bool IsPathInside(const std::filesystem::path& root, const std::filesystem::path& candidate);

// UTF-8/binary safe file I/O. WriteFileAtomic stages into a sibling temp file
// and atomically replaces the destination so a crash mid-write cannot corrupt
// an existing script or queue file.
bool ReadFileAll(const std::filesystem::path& p, std::string& out, std::string& err,
                 size_t maxBytes = 128ULL * 1024ULL * 1024ULL);
bool WriteFileAtomic(const std::filesystem::path& p, const std::string& data, std::string& err);
