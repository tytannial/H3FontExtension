#include "H3FontExtension.h"
#include "hook/binkw32hack.h"
#include "log.h"

static bool gPluginOn = false;

/**
 * @brief 读取游戏可执行文件的 PE 入口点（RVA）识别版本
 *
 * 与 H3Version 的做法一致：纯内存读取，不依赖 HD Mod / patcher，
 * 可在 DllMain（loader lock 内）安全调用。
 */
static uint32_t getGameEntryPoint()
{
    const auto* dosHeader = reinterpret_cast<const IMAGE_DOS_HEADER*>(0x400000);
    const auto* ntHeaders = reinterpret_cast<const IMAGE_NT_HEADERS*>(
        reinterpret_cast<const uint8_t*>(dosHeader) + dosHeader->e_lfanew);
    return ntHeaders->OptionalHeader.AddressOfEntryPoint;
}

/** @brief 当前可执行文件是否为受支持的游戏版本 */
static bool isSupportedGame()
{
    switch (getGameEntryPoint())
    {
    case 0x19A0AE: // RoE 1.0
    case 0x21A2B4: // SoD 3.1（中文版）
    case 0x21A884: // SoD Complete
    case 0x21A944: // SoD（旧版）
    case 0x21AB84: // SoD Polish Gold
    case 0x239C00: // HotA
    case 0x301000: // ERA / WoG（h3era.exe / h3era HD.exe，SoD 3.2 基座 + WoG 扩展）
        return true;
    default:
        return false;
    }
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID /*lpReserved*/)
{
    if (DLL_PROCESS_ATTACH == ul_reason_for_call)
    {
        if (gPluginOn)
        {
            return TRUE;
        }
        gPluginOn = true;

        // BinkW32 代理必须始终保持加载：版本不匹配时仅跳过插件初始化，
        // 绝不返回 FALSE 卸载 DLL（否则游戏将无法解析 binkw32 导入导致启动失败）
        loadBinkw32FuncEntry();

        if (isSupportedGame())
            H3FontExtension::init(hModule, getGameEntryPoint());
    }
    else if (DLL_PROCESS_DETACH == ul_reason_for_call)
    {
        // 关闭日志句柄（正常退出路径；TerminateProcess 下不执行）
        H3FontExtension::shutdownLog();
    }
    return TRUE;
}
