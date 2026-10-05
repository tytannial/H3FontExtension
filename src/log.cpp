//===----------------------------------------------------------------------===//
// 日志：写入插件 DLL 同目录的 H3CN.log（UTF-8）
//
// 仅保留最后一次运行的日志：initLog 时截断文件并持有句柄；
// 写入直接复用句柄（诊断日志可能高频写入，避免每行开关文件）。
// DLL_PROCESS_DETACH 时经 shutdownLog 关闭句柄。
//===----------------------------------------------------------------------===//

#include "log.h"

#include <cstdarg>
#include <cstdio>

namespace H3FontExtension
{
    /** @brief 日志文件句柄（initLog 成功后有效，INVALID_HANDLE_VALUE = 不可用） */
    static HANDLE gLogFile = INVALID_HANDLE_VALUE;

    /** @brief 实际写入（带时间戳与级别；句柄无效时为空操作） */
    static void writeLog(const char* level, const char* format, va_list args)
    {
        if (gLogFile == INVALID_HANDLE_VALUE)
            return;

        char message[1024] = {};
        std::vsnprintf(message, sizeof(message), format, args);

        SYSTEMTIME st = {};
        ::GetLocalTime(&st);

        char line[1200] = {};
        const int lineLen = std::snprintf(line, sizeof(line),
            "[%04u-%02u-%02u %02u:%02u:%02u] [%s] %s\r\n",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
            level, message);
        if (lineLen <= 0)
            return;

        const DWORD toWrite = static_cast<DWORD>(
            (lineLen < static_cast<int>(sizeof(line))) ? lineLen : static_cast<int>(sizeof(line)) - 1);
        DWORD written = 0;
        ::WriteFile(gLogFile, line, toWrite, &written, nullptr);
    }

    void initLog(HMODULE hModule)
    {
        wchar_t path[MAX_PATH] = {};
        const DWORD len = ::GetModuleFileNameW(hModule, path, MAX_PATH);
        if (len == 0 || len >= MAX_PATH)
            return;

        wchar_t* fileName = ::wcsrchr(path, L'\\');
        if (!fileName)
            return;
        *(fileName + 1) = L'\0';
        if (::wcscat_s(path, L"H3CN.log") != 0)
            return;

        // 仅保留最后一次运行的日志：CREATE_ALWAYS 截断旧内容并保持句柄
        // （FILE_APPEND_DATA 权限下每次写入自动追加到文件尾）
        gLogFile = ::CreateFileW(path, FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (gLogFile == INVALID_HANDLE_VALUE)
            return;

        logInfo("=== H3FontExtension 日志开始 ===");
    }

    void shutdownLog()
    {
        if (gLogFile != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(gLogFile);
            gLogFile = INVALID_HANDLE_VALUE;
        }
    }

    void logInfo(const char* format, ...)
    {
        va_list args;
        va_start(args, format);
        writeLog("INFO", format, args);
        va_end(args);
    }

    void logError(const char* format, ...)
    {
        va_list args;
        va_start(args, format);
        writeLog("ERROR", format, args);
        va_end(args);
    }

} // namespace H3FontExtension
