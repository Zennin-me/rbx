#pragma once
#include "LicenseFlow.hpp"

namespace license_prompt {
// Match LyricaLoader.cpp's prompt_for_key: preserve the console input mode,
// suppress echoed input during login, and let the reference flow own retries.
inline DWORD login(const license_gate::Config& config,const std::wstring& locker,
    const std::function<DWORD(wchar_t*)>& authorize)
{
    const HANDLE input=GetStdHandle(STD_INPUT_HANDLE);DWORD mode=0;
    const bool restore=GetConsoleMode(input,&mode)!=FALSE;
    if(restore)SetConsoleMode(input,(mode|ENABLE_PROCESSED_INPUT|ENABLE_LINE_INPUT)&~ENABLE_ECHO_INPUT);
    struct Restore {HANDLE input;DWORD mode;bool enabled;~Restore(){if(enabled)SetConsoleMode(input,mode);}} guard{input,mode,restore};
    SetConsoleTitleW(L"bewst.me");
    return license_flow::login(config,locker,authorize);
}
}
