#pragma once
#include <windows.h>

/*
 * This loader's release id.
 *
 * bewst.me compares it against the minimum it advertises at
 * /api/lootlabs/version, and a build below that minimum cannot obtain a key.
 * Bump buildNumber for every release and publish the same latest/minimum in
 * the server's version.json; an old EXE then stops working instead of quietly
 * running against a newer API.
 *
 * The licensing service keys off channel and build, not the game, so this
 * loader shares the reference channel. The deployed server currently answers
 * latest = minimum = 2026120702; if that minimum is raised, raise this value
 * with it or the gate returns ERROR_OLD_WIN_VERSION before any unlock.
 */
namespace bewst
{
    inline constexpr wchar_t releaseChannel[] = L"3.6";
    inline constexpr DWORD buildNumber = 2026120702;
    inline constexpr wchar_t versionText[] = L"1.0.0";
}
