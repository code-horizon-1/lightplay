#include "app/crash_handler.hpp"
#include <algorithm>
#include <cstddef>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#include <cwchar>
namespace {
// Precomputed at install time: the handler runs in a possibly corrupted
// process, so it must not allocate, use Qt, or touch the heap.
wchar_t g_dumpDir[MAX_PATH] = {};
LONG WINAPI crashFilter(EXCEPTION_POINTERS* info) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t path[MAX_PATH];
    if (std::swprintf(path, MAX_PATH,
            L"%s\\LightPlay-crash-%04u%02u%02u-%02u%02u%02u-%lu.dmp",
            g_dumpDir, static_cast<unsigned int>(st.wYear),
            static_cast<unsigned int>(st.wMonth),
            static_cast<unsigned int>(st.wDay),
            static_cast<unsigned int>(st.wHour),
            static_cast<unsigned int>(st.wMinute),
            static_cast<unsigned int>(st.wSecond), GetCurrentProcessId()) < 0) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION mei{};
        mei.ThreadId = GetCurrentThreadId();
        mei.ExceptionPointers = info;
        mei.ClientPointers = FALSE;
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
                          MiniDumpNormal, info ? &mei : nullptr, nullptr,
                          nullptr);
        CloseHandle(file);
    }
    return EXCEPTION_CONTINUE_SEARCH;  // let Windows terminate normally
}
} // namespace
#endif
namespace lightplay::app {
void installLocalCrashDumpHandler(const QString& dumpDir) {
#ifdef _WIN32
    const std::wstring wide = dumpDir.toStdWString();
    if (wide.size() >= static_cast<std::size_t>(MAX_PATH - 64)) return;
    std::copy(wide.begin(), wide.end(), g_dumpDir);
    g_dumpDir[wide.size()] = L'\0';
    CreateDirectoryW(g_dumpDir, nullptr);
    SetUnhandledExceptionFilter(&crashFilter);
#else
    Q_UNUSED(dumpDir);
#endif
}
} // namespace lightplay::app
