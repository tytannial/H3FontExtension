//===----------------------------------------------------------------------===//
// ERA 共存适配实现（声明与策略说明见 eraCompat.h）
//===----------------------------------------------------------------------===//

#include "eraCompat.h"

#include "H3FontExtensionInternal.h"
#include "log.h"

#include <cstdint>
#include <cstring>

namespace H3FontExtension
{
    /** @brief patcher 实例（initEraCompat 设置） */
    static PatcherInstance* gPluginInstance = nullptr;

    /** @brief 当前运行环境（入口点判定，运行期由 ERA 模块检测复核） */
    static gameEnvironment gEnvironment = gameEnvironment::original;

    // ============================================================
    // Hook 地址快照与覆盖检测
    // ============================================================

    /** @brief 文本/测量 Hook 地址（与 ERA Rainbow 文本 Hook 重叠的地址集合） */
    constexpr uintptr_t kTextHookAddrs[] = {
        0x4B51F0, // 文本绘制入口（ERA 不 hook，立即安装）
        0x4B5500, // 单字符宽度（ERA 不 hook，立即安装）
        0x4B5530, // 字符串总宽度（ERA 不 hook，立即安装）
        0x4B5580, // 文本行数（ERA 会覆盖，延迟安装）
        0x4B5680, // 首行宽度（ERA 会覆盖，延迟安装）
        0x4B56F0, // 最长行宽度（ERA 会覆盖，延迟安装）
        0x4B5770, // 最长单词宽度（ERA 会覆盖，延迟安装）
        0x4B57E0, // 换行后最大宽度（ERA 会覆盖，延迟安装）
        0x4B58F0, // 文本拆分（ERA 会覆盖，延迟安装）
    };
    constexpr std::size_t kNumTextHooks = sizeof(kTextHookAddrs) / sizeof(kTextHookAddrs[0]);
    constexpr std::size_t kImmediateHookCount = 3; // 前 3 个在 init 中立即安装

    static uint8_t gHookSnapshot[kNumTextHooks] = {};
    static bool gSnapshotCaptured[kNumTextHooks] = {};
    static bool gConflictReported[kNumTextHooks] = {};
    static bool gEraPresenceLogged = false;
    static bool gMeasureHooksInstalled = false;
    static bool gEraModuleChecked = false; ///< 运行期 ERA 模块复核是否已执行（仅一次）

    // ------------------------------------------------------------
    // wogcn 对话框宽度固定补丁的检测与恢复（动态弹出框适配）
    // ------------------------------------------------------------
    //
    // 原版 CalculateNormalDialogSize 在 0x4F6569/0x4F6599 调用
    // font::longest_word_length / font::LongestLineWidth 动态计算宽度；
    // 旧版 wogcn（Chinese_Rainbow_Plugin/main.pas）把这两处 8 字节改写为
    // "mov eax, 0x180 + nop×3"（固定 384px），导致弹出框大小钉死。
    // 本插件 DllMain 早于 wogcn（由 ERA 运行期 LoadLibrary）执行，
    // 可快照原始指令；运行期发现不符即恢复，宽度重归测量 Hook 动态计算。

    /** @brief wogcn 固定对话框宽度的代码位置 */
    constexpr uintptr_t kDialogWidthAddrs[] = { 0x4F6569, 0x4F6599 };
    constexpr std::size_t kNumDialogWidthPatches = sizeof(kDialogWidthAddrs) / sizeof(kDialogWidthAddrs[0]);
    constexpr std::size_t kDialogWidthPatchLen = 8; // wogcn 写入 5 字节 mov + 3 字节 nop

    static uint8_t gDialogWidthSnapshot[kNumDialogWidthPatches][kDialogWidthPatchLen] = {};
    static bool gDialogWidthSnapshotValid = false;

    /** @brief 读取代码地址首字节 */
    static inline uint8_t readCodeByte(uintptr_t addr)
    {
        return *reinterpret_cast<volatile const uint8_t*>(addr);
    }

    /** @brief 判断地址是否位于指定模块的映射范围内 */
    static bool isAddrInModule(HMODULE module, uintptr_t addr)
    {
        if (!module)
            return false;

        const auto* base = reinterpret_cast<const uint8_t*>(module);
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE)
            return false;

        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE)
            return false;

        const uintptr_t begin = reinterpret_cast<uintptr_t>(base);
        return addr >= begin && addr < begin + nt->OptionalHeader.SizeOfImage;
    }

    /** @brief 获取 ERA 主模块句柄（旧部署为 era_.dll，兼容 era.dll 命名） */
    static HMODULE findEraModule()
    {
        HMODULE era = ::GetModuleHandleA("era_.dll");
        return era ? era : ::GetModuleHandleA("era.dll");
    }

    /** @brief 首次检测到 ERA 模块时记录日志（含模块路径） */
    static void logEraPresenceOnce()
    {
        if (gEraPresenceLogged)
            return;

        const HMODULE era = findEraModule();
        if (!era)
            return;

        gEraPresenceLogged = true;

        char path[MAX_PATH] = {};
        ::GetModuleFileNameA(era, path, MAX_PATH);
        logInfo("检测到 ERA 模块：%s", path);
        logInfo("ERA 共存模式：将检测文本 Hook 覆盖情况（旧版 ERA Rainbow 与 patcher_x86 引擎不互通）");
    }

    /**
     * @brief 检测文本 Hook 是否被外部覆盖（每个地址仅报告一次）
     *
     * 在 DDraw 初始化与文本绘制早期调用。若发现首字节与安装时快照不一致，
     * 解析跳转目标并判定是否为 ERA 模块，输出错误日志。
     */
    static void detectHookOverwrites()
    {
        for (std::size_t i = 0; i < kNumTextHooks; ++i)
        {
            if (!gSnapshotCaptured[i] || gConflictReported[i])
                continue;

            const uintptr_t addr = kTextHookAddrs[i];
            const uint8_t now = readCodeByte(addr);
            if (now == gHookSnapshot[i])
                continue;

            gConflictReported[i] = true;

            uintptr_t target = 0;
            if (now == 0xE9)
            {
                int32_t rel = 0;
                std::memcpy(&rel, reinterpret_cast<const void*>(addr + 1), sizeof(rel));
                target = addr + 5 + static_cast<uintptr_t>(static_cast<intptr_t>(rel));
            }

            const HMODULE era = findEraModule();
            if (target != 0 && era != nullptr && isAddrInModule(era, target))
            {
                logError("文本 Hook 0x%08X 已被旧版 ERA（Rainbow）接管（跳转目标 0x%08X 位于 ERA 模块），"
                    "该地址的字体测量/绘制将由 ERA 逻辑优先处理",
                    static_cast<unsigned>(addr), static_cast<unsigned>(target));
            }
            else
            {
                logError("文本 Hook 0x%08X 被外部程序覆盖：首字节 0x%02X -> 0x%02X%s",
                    static_cast<unsigned>(addr), gHookSnapshot[i], now,
                    target != 0 ? "（跳转指令）" : "");
            }
        }
    }

    void installImmediateTextHooks()
    {
        gPluginInstance->WriteHiHook(0x4B51F0, SPLICE_, DIRECT_, THISCALL_, H3Font_DrawText);
        gPluginInstance->WriteHiHook(0x4B5500, SPLICE_, DIRECT_, THISCALL_, H3Font_GetCharacterWidth);
        gPluginInstance->WriteHiHook(0x4B5530, SPLICE_, DIRECT_, THISCALL_, H3Font_GetStringWidth);
    }

    void captureEraCompatSnapshots()
    {
        // 已安装 Hook 首字节快照：供运行期覆盖检测
        for (std::size_t i = 0; i < kImmediateHookCount; ++i)
        {
            gHookSnapshot[i] = readCodeByte(kTextHookAddrs[i]);
            gSnapshotCaptured[i] = true;
        }

        // 对话框宽度计算指令快照（wogcn 会固定为 0x180；wogcn 由 ERA 运行期
        // LoadLibrary，晚于本插件 DllMain，此处可确保快照为原始指令）
        for (std::size_t i = 0; i < kNumDialogWidthPatches; ++i)
        {
            std::memcpy(gDialogWidthSnapshot[i],
                reinterpret_cast<const void*>(kDialogWidthAddrs[i]),
                kDialogWidthPatchLen);
        }
        gDialogWidthSnapshotValid = true;
    }

    bool installMeasureHooks()
    {
        if (gMeasureHooksInstalled)
            return false;
        gMeasureHooksInstalled = true;

        gPluginInstance->WriteHiHook(0x4B5580, SPLICE_, DIRECT_, THISCALL_, H3Font_GetLineCount);
        gPluginInstance->WriteHiHook(0x4B5680, SPLICE_, DIRECT_, THISCALL_, H3Font_LineWidth);
        gPluginInstance->WriteHiHook(0x4B56F0, SPLICE_, DIRECT_, THISCALL_, H3Font_GetLineWidth);
        gPluginInstance->WriteHiHook(0x4B5770, SPLICE_, DIRECT_, THISCALL_, H3Font_GetWordWidth);
        gPluginInstance->WriteHiHook(0x4B57E0, SPLICE_, DIRECT_, THISCALL_, H3Font_GetLineWrapWidth);
        gPluginInstance->WriteHiHook(0x4B58F0, SPLICE_, DIRECT_, THISCALL_, H3Font_SplitTextIntoLines);

        // 补采快照：供后续覆盖检测（正常情况下此后不应再被覆盖）
        for (std::size_t i = kImmediateHookCount; i < kNumTextHooks; ++i)
        {
            gHookSnapshot[i] = readCodeByte(kTextHookAddrs[i]);
            gSnapshotCaptured[i] = true;
        }

        return true;
    }

    /**
     * @brief 恢复被 wogcn 固定的对话框宽度计算（动态弹出框适配）
     *
     * 原版 CalculateNormalDialogSize 在 0x4F6569/0x4F6599 调用
     * font::longest_word_length / font::LongestLineWidth 计算动态宽度；
     * 旧版 wogcn 把这两处改写为 mov eax, 0x180（固定 384px）。
     * 检测到与启动快照不符时恢复原始指令，使宽度重新由本插件的
     * 测量 Hook（0x4B5770/0x4B56F0）动态提供。幂等：无改动时零开销。
     */
    static void restoreDynamicDialogWidth()
    {
        if (!gDialogWidthSnapshotValid)
            return;

        for (std::size_t i = 0; i < kNumDialogWidthPatches; ++i)
        {
            const uintptr_t addr = kDialogWidthAddrs[i];
            auto* code = reinterpret_cast<uint8_t*>(addr);
            if (std::memcmp(code, gDialogWidthSnapshot[i], kDialogWidthPatchLen) == 0)
                continue;

            DWORD oldProtect = 0;
            if (!::VirtualProtect(code, kDialogWidthPatchLen, PAGE_EXECUTE_READWRITE, &oldProtect))
                continue;

            std::memcpy(code, gDialogWidthSnapshot[i], kDialogWidthPatchLen);
            ::VirtualProtect(code, kDialogWidthPatchLen, oldProtect, &oldProtect);
            ::FlushInstructionCache(::GetCurrentProcess(), code, kDialogWidthPatchLen);

            logInfo("检测到 wogcn 固定对话框宽度补丁：已恢复 0x%08X 的动态宽度计算",
                static_cast<unsigned>(addr));
        }
    }

    /**
     * @brief 运行期复核 ERA 模块（仅执行一次，入口点误判兜底）
     *
     * 入口点未识别出 ERA 但检测到 ERA 模块时切换环境。此时原版路径可能已立即
     * 安装测量 Hook（会被 ERA OnAfterWoG 覆盖），重置门闩以便在首绘时机重装。
     */
    static void refreshEraEnvironmentOnce()
    {
        if (gEraModuleChecked)
            return;
        gEraModuleChecked = true;

        if (gEnvironment == gameEnvironment::era || findEraModule() == nullptr)
            return;

        gEnvironment = gameEnvironment::era;
        gMeasureHooksInstalled = false;
        logInfo("运行期检测到 ERA 模块：切换为 ERA 共存模式（测量 Hook 将重装到链外层）");
    }

    void initEraCompat(PatcherInstance* instance, uint32_t gameEntryPoint)
    {
        gPluginInstance = instance;

        const bool era = (gameEntryPoint == EraGameEntryPoint);
        gEnvironment = era ? gameEnvironment::era : gameEnvironment::original;
        logInfo("运行环境：%s", era ? "ERA 共存模式" : "原版");
        logEraPresenceOnce();
    }

    bool isEraEnvironment()
    {
        return gEnvironment == gameEnvironment::era;
    }

    void onDirectDrawInitEraCompat()
    {
        // ERA 共存适配：DDraw 初始化时机晚于 ERA 主模块加载，复核环境并检测 Hook 覆盖
        // （原版环境不执行任何 ERA 专属逻辑）
        refreshEraEnvironmentOnce();
        if (gEnvironment == gameEnvironment::era)
        {
            logEraPresenceOnce();
            detectHookOverwrites();
        }
    }

    void ensureEraCompatibility()
    {
        refreshEraEnvironmentOnce();

        if (gEnvironment != gameEnvironment::era)
            return;

        if (installMeasureHooks())
            logInfo("测量 Hook 已在首绘时机安装（位于 ERA Hook 链外层）");
        restoreDynamicDialogWidth();
        detectHookOverwrites();
    }

} // namespace H3FontExtension
