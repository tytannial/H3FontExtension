//===----------------------------------------------------------------------===//
// ERA 共存适配实现（声明与策略说明见 eraCompat.h）
//===----------------------------------------------------------------------===//

#include "eraCompat.h"

#include "H3FontExtensionInternal.h"
#include "eraText.h"
#include "hookResolver.h"
#include "log.h"

#include <cstdint>
#include <cstring>
#include <cwchar>

namespace H3FontExtension
{
    /** @brief patcher 实例（initEraCompat 设置） */
    static PatcherInstance* gPluginInstance = nullptr;

    /** @brief 当前运行环境（仅在检测到 ERA 已挂载后切换为 era） */
    static gameEnvironment gEnvironment = gameEnvironment::original;

    /** @brief 是否已检测到 ERA 挂载（候选进程等待检测） */
    bool gEraCompatPending = false;

    /** @brief ERA Text.OldClosingBracketOpt（单个 } 清空全部打开标签） */
    static bool gEraOldClosingBracketOpt = false;

    void setEraGameDir(const wchar_t* gameDir)
    {
        gEraOldClosingBracketOpt = false;
        if (!gameDir || !*gameDir)
            return;

        wchar_t path[MAX_PATH] = {};
        swprintf_s(path, L"%s\\heroes3.ini", gameDir);

        wchar_t value[32] = {};
        ::GetPrivateProfileStringW(L"Era", L"Text.OldClosingBracketOpt", L"",
            value, static_cast<DWORD>(sizeof(value) / sizeof(value[0])), path);

        // ERA TOption.Bool：Trim 后非空且不为 "0" 即 true
        wchar_t* begin = value;
        while (*begin == L' ' || *begin == L'\t')
            ++begin;
        wchar_t* end = begin + wcslen(begin);
        while (end > begin && (end[-1] == L' ' || end[-1] == L'\t'))
            --end;
        *end = L'\0';
        gEraOldClosingBracketOpt = (*begin != L'\0' && wcscmp(begin, L"0") != 0);
    }

    bool isEraOldClosingBracketOpt()
    {
        return gEraOldClosingBracketOpt;
    }

    // ============================================================
    // Hook 地址快照与覆盖检测
    // ============================================================

    struct textHookSpec
    {
        const char* name;
        uintptr_t preferred; ///< 3.2/HD/HotA 已知地址
        const char* signature; ///< IDA 风格入口签名（唯一）
    };

    /** @brief 文本/测量 Hook 地址与签名（与 ERA Rainbow 文本 Hook 重叠的地址集合） */
    const textHookSpec kTextHookSpecs[] = {
        { "font::DrawBoundedString", 0x4B51F0, "55 8B EC 83 EC 18 8B 55 ? 53 56 33 F6" }, // 文本绘制入口（ERA 不 hook，立即安装）
        { "font::GetCharacterWidth", 0x4B5500, "55 8B EC 8B 45 ? 25 FF 00 00 00 83 C0 05" }, // 单字符宽度（ERA 不 hook，立即安装）
        { "font::get_string_width", 0x4B5530, "55 8B EC 56 8B 75 ? 33 C0 8A 16" }, // 字符串总宽度（ERA 不 hook，立即安装）
        { "font::LineLength", 0x4B5580, "55 8B EC 83 EC 0C 53 56 8B D9 57 8B 7D ? 83 C9 FF 33 C0 33 F6 F2 AE F7 D1 49 33 FF" }, // 文本行数（ERA 会覆盖，延迟安装）
        { "font::LineWidth", 0x4B5680, "55 8B EC 53 56 8B D9 57" }, // 首行宽度（ERA 会覆盖，延迟安装）
        { "font::LongestLineWidth", 0x4B56F0, "55 8B EC 51 53 56 8B D9 57" }, // 最长行宽度（ERA 会覆盖，延迟安装）
        { "font::longest_word_length", 0x4B5770, "55 8B EC 56 8B 75 ? 33 C0 80 3E 00" }, // 最长单词宽度（ERA 会覆盖，延迟安装）
        { "font::LongestWrappedLineWidth", 0x4B57E0, "55 8B EC 83 EC 0C 53 56 8B D9 57 8B 7D ? 83 C9 FF 33 C0 33 F6 F2 AE F7 D1 49 89 45" }, // 换行后最大宽度（ERA 会覆盖，延迟安装）
        { "font::SoD_FillLinesVector", 0x4B58F0, "55 8B EC 6A FF 68 D8 BA 62 00" }, // 文本拆分（ERA 会覆盖，延迟安装）
    };
    constexpr std::size_t kNumTextHooks = sizeof(kTextHookSpecs) / sizeof(kTextHookSpecs[0]);
    constexpr std::size_t kImmediateHookCount = 3; // 前 3 个在 init 中立即安装
    constexpr std::size_t kHookSnapshotSize = 5;  // E9 + rel32：比较完整跳转指令而非仅首字节

    /** @brief 运行时解析后的 Hook 地址（全部有效才会安装 Hook） */
    static uintptr_t gTextHookAddrs[kNumTextHooks] = {};
    static bool gTextHooksResolved = false;
    static uint8_t gHookSnapshot[kNumTextHooks][kHookSnapshotSize] = {};
    static bool gSnapshotCaptured[kNumTextHooks] = {};
    static bool gConflictReported[kNumTextHooks] = {};
    static bool gEraPresenceLogged = false;
    static bool gMeasureHooksInstalled = false;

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
    constexpr std::size_t kNumDialogWidthPatches = 2;
    static uintptr_t gDialogWidthAddrs[kNumDialogWidthPatches] = {};
    constexpr std::size_t kDialogWidthPatchLen = 8; // wogcn 写入 5 字节 mov + 3 字节 nop

    static uint8_t gDialogWidthSnapshot[kNumDialogWidthPatches][kDialogWidthPatchLen] = {};
    static bool gDialogWidthSnapshotValid = false;

    /** @brief 读取代码地址首字节 */
    static inline uint8_t readCodeByte(uintptr_t addr)
    {
        return *reinterpret_cast<volatile const uint8_t*>(addr);
    }

    /** @brief 比较 Hook 入口的完整跳转指令快照 */
    static bool isHookOverwritten(std::size_t index)
    {
        if (!gSnapshotCaptured[index])
            return false;

        return std::memcmp(reinterpret_cast<const void*>(gTextHookAddrs[index]),
            gHookSnapshot[index], kHookSnapshotSize) != 0;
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

    // ============================================================
    // ERA NameColor API 监听（动态注册的命名颜色）
    // ============================================================

    /** @brief era.dll 导出的 NameColor 签名 */
    using eraNameColorFn = void(__stdcall*)(int32_t color32, const char* name);

    static HMODULE findEraModule();

    /**
     * @brief Hook era.dll!NameColor：记录模组动态注册的颜色后转发原函数
     *
     * ERA 的标准颜色在 Rainbow.NameStdColors 中直接写内部字典，不经过该导出；
     * 这里只需捕获模组通过 Extern.NameColor 注册的额外颜色。
     */
    static void __stdcall eraNameColor_Hook(HiHook* h, int32_t color32, const char* name)
    {
        if (name && *name)
            registerEraDynamicColor(name, static_cast<uint32_t>(color32));

        const auto original = reinterpret_cast<eraNameColorFn>(h->GetDefaultFunc());
        if (original)
            original(color32, name);
    }

    static bool gNameColorHookInstalled = false;

    /** @brief 若 era 模块已加载且导出 NameColor，则安装一次监听 Hook */
    static void installEraNameColorHook()
    {
        if (gNameColorHookInstalled || !gPluginInstance)
            return;

        const HMODULE era = findEraModule();
        if (!era)
            return;

        const FARPROC proc = ::GetProcAddress(era, "NameColor");
        if (!proc)
            return;

        gPluginInstance->WriteHiHook(reinterpret_cast<uintptr_t>(proc),
            SPLICE_, EXTENDED_, STDCALL_, eraNameColor_Hook);
        gNameColorHookInstalled = true;
        logInfo("已监听 ERA NameColor API（动态命名颜色）");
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
        logInfo("检测到 ERA 模块已加载且文本 Hook 已挂载，激活 ERA 兼容模式");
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
            if (!gSnapshotCaptured[i] || gConflictReported[i] || !isHookOverwritten(i))
                continue;

            gConflictReported[i] = true;

            const uintptr_t addr = gTextHookAddrs[i];
            const uint8_t now = readCodeByte(addr);
            uintptr_t target = 0;
            if (now == 0xE9)
            {
                int32_t rel = 0;
                std::memcpy(&rel, reinterpret_cast<const void*>(addr + 1), sizeof(rel));
                target = addr + 5 + static_cast<uintptr_t>(static_cast<intptr_t>(rel));
            }

            const HMODULE era = findEraModule();
            if (era != nullptr)
            {
                // ERA 的 ApiJack 通过 FastMM 堆上的 SpliceBridge 跳转，目标通常不在
                // era 模块映射范围内；因此以“era 模块已加载 + 入口被覆盖”为准。
                logInfo("文本 Hook 0x%08X 已被 ERA 挂载覆盖（跳转目标 0x%08X%s），"
                    "将重装本插件 Hook 到其链外层",
                    static_cast<unsigned>(addr), static_cast<unsigned>(target),
                    (target != 0 && isAddrInModule(era, target)) ? "，位于 ERA 模块" : "");
            }
            else
            {
                logError("文本 Hook 0x%08X 被外部程序覆盖：首字节 0x%02X -> 0x%02X%s",
                    static_cast<unsigned>(addr), gHookSnapshot[i][0], now,
                    target != 0 ? "（跳转指令）" : "");
            }
        }
    }

    bool resolveTextHookAddresses()
    {
        if (gTextHooksResolved)
            return true;

        bool allResolved = true;
        for (std::size_t i = 0; i < kNumTextHooks; ++i)
        {
            gTextHookAddrs[i] = resolveBySignature(kTextHookSpecs[i].name,
                kTextHookSpecs[i].preferred, kTextHookSpecs[i].signature);
            if (!gTextHookAddrs[i])
                allResolved = false;
        }
        gTextHooksResolved = allResolved;
        if (!allResolved)
            logError("9 个文本 Hook 未全部解析成功，跳过全部字体扩展 Hook 安装");
        return allResolved;
    }

    void installImmediateTextHooks()
    {
        if (!gTextHooksResolved || !gPluginInstance)
            return;
        gPluginInstance->WriteHiHook(gTextHookAddrs[0], SPLICE_, DIRECT_, THISCALL_, H3Font_DrawText);
        gPluginInstance->WriteHiHook(gTextHookAddrs[1], SPLICE_, DIRECT_, THISCALL_, H3Font_GetCharacterWidth);
        gPluginInstance->WriteHiHook(gTextHookAddrs[2], SPLICE_, DIRECT_, THISCALL_, H3Font_GetStringWidth);
    }

    /** @brief 采集全部文本 Hook 入口的跳转指令快照 */
    static void captureTextHookSnapshots()
    {
        if (!gTextHooksResolved)
            return;
        for (std::size_t i = 0; i < kNumTextHooks; ++i)
        {
            std::memcpy(gHookSnapshot[i],
                reinterpret_cast<const void*>(gTextHookAddrs[i]),
                kHookSnapshotSize);
            gSnapshotCaptured[i] = true;
        }
    }

    /** @brief 由 CalculateNormalDialogSize 函数签名定位两个 wogcn 固定宽度补丁点 */
    static bool resolveDialogWidthTargets()
    {
        const uintptr_t function = resolveBySignature("CalculateNormalDialogSize",
            0x4F6410, "55 8B EC 83 EC 2C 53 56 57 8B F1");
        if (!function)
            return false;

        gDialogWidthAddrs[0] = function + (0x4F6569u - 0x4F6410u);
        gDialogWidthAddrs[1] = function + (0x4F6599u - 0x4F6410u);
        // 两处原指令均为 push eax（wogcn 会把这里改成固定宽度）
        if (*reinterpret_cast<const uint8_t*>(gDialogWidthAddrs[0]) != 0x50
            || *reinterpret_cast<const uint8_t*>(gDialogWidthAddrs[1]) != 0x50)
        {
            logError("对话框宽度补丁点校验失败，跳过 wogcn 宽度恢复");
            return false;
        }
        return true;
    }

    void captureEraCompatSnapshots()
    {
        // 已安装 Hook 的完整跳转指令快照：供 ERA 挂载检测与覆盖诊断
        captureTextHookSnapshots();

        // 对话框宽度计算指令快照（wogcn 会固定为 0x180；wogcn 由 ERA 运行期
        // LoadLibrary，晚于本插件 DllMain，此处可确保快照为原始指令）
        gDialogWidthSnapshotValid = resolveDialogWidthTargets();
        for (std::size_t i = 0; gDialogWidthSnapshotValid && i < kNumDialogWidthPatches; ++i)
        {
            std::memcpy(gDialogWidthSnapshot[i],
                reinterpret_cast<const void*>(gDialogWidthAddrs[i]),
                kDialogWidthPatchLen);
        }
    }

    /** @brief 写入 6 个测量 Hook（不做重复安装保护） */
    static void writeMeasureHooks()
    {
        if (!gTextHooksResolved || !gPluginInstance)
            return;
        gPluginInstance->WriteHiHook(gTextHookAddrs[3], SPLICE_, DIRECT_, THISCALL_, H3Font_GetLineCount);
        gPluginInstance->WriteHiHook(gTextHookAddrs[4], SPLICE_, DIRECT_, THISCALL_, H3Font_LineWidth);
        gPluginInstance->WriteHiHook(gTextHookAddrs[5], SPLICE_, DIRECT_, THISCALL_, H3Font_GetLineWidth);
        gPluginInstance->WriteHiHook(gTextHookAddrs[6], SPLICE_, DIRECT_, THISCALL_, H3Font_GetWordWidth);
        gPluginInstance->WriteHiHook(gTextHookAddrs[7], SPLICE_, DIRECT_, THISCALL_, H3Font_GetLineWrapWidth);
        gPluginInstance->WriteHiHook(gTextHookAddrs[8], SPLICE_, DIRECT_, THISCALL_, H3Font_SplitTextIntoLines);
    }

    bool installMeasureHooks()
    {
        if (gMeasureHooksInstalled || !gTextHooksResolved)
            return false;
        gMeasureHooksInstalled = true;
        writeMeasureHooks();
        return true;
    }

    /** @brief 6 个测量 Hook 是否已被 ERA（或其它程序）覆盖 */
    static bool isAnyMeasureHookOverwritten()
    {
        for (std::size_t i = kImmediateHookCount; i < kNumTextHooks; ++i)
        {
            if (isHookOverwritten(i))
                return true;
        }
        return false;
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
            const uintptr_t addr = gDialogWidthAddrs[i];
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

    void initEraCompat(PatcherInstance* instance, uint32_t gameEntryPoint)
    {
        gPluginInstance = instance;
        installEraNameColorHook();

        // 入口点/已加载模块只作为候选线索，真正激活兼容必须等到检测到 ERA 挂载
        const bool eraEntry = (gameEntryPoint == EraGameEntryPoint);
        const bool eraLoaded = (findEraModule() != nullptr);
        gEnvironment = gameEnvironment::original;
        gEraCompatPending = eraEntry || eraLoaded;

        if (gEraCompatPending)
        {
            logInfo("运行环境：ERA 候选（入口点=%s，era 模块已加载=%s），等待检测到 ERA 挂载后激活兼容",
                eraEntry ? "ERA" : "非 ERA", eraLoaded ? "是" : "否");
        }
        else
        {
            logInfo("运行环境：原版（未检测到 ERA，兼容模式关闭）");
        }
    }

    bool isEraEnvironment()
    {
        return gEnvironment == gameEnvironment::era;
    }

    /**
     * @brief 尝试检测 ERA 挂载并在确认后激活兼容
     *
     * 判据：era 模块已加载，且 6 个测量 Hook 的入口跳转已被覆盖
     * （旧版 ERA Rainbow 在 OnAfterWoG 中通过 ApiJack 替换这些入口）。
     */
    static bool tryActivateEraCompatibility(const char* reason)
    {
        if (!gEraCompatPending)
            return false;
        if (findEraModule() == nullptr)
            return false;
        installEraNameColorHook();
        if (!isAnyMeasureHookOverwritten())
            return false;

        logEraPresenceOnce();
        detectHookOverwrites();

        gEnvironment = gameEnvironment::era;
        gEraCompatPending = false;

        // ERA 模式使用规范化后的 EML 标签语义，清空此前按原版语义构建的布局缓存
        clearLayoutCache();

        // 重装到 ERA Hook 链外层（覆盖 ERA 的跳转），并刷新之后的基线快照
        writeMeasureHooks();
        captureTextHookSnapshots();
        restoreDynamicDialogWidth();

        logInfo("检测到 ERA 已挂载（%s）：已激活 ERA 兼容模式并重装测量 Hook", reason);
        return true;
    }

    void onDirectDrawInitEraCompat()
    {
        if (!gEraCompatPending)
            return;

        tryActivateEraCompatibility("DirectDraw 初始化");
    }

    void ensureEraCompatibility()
    {
        if (!gEraCompatPending)
            return;

        tryActivateEraCompatibility("文本绘制");
    }

} // namespace H3FontExtension
