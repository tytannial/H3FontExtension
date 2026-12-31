#include "H3FontExtensionInternal.h"

#include "chatInput.h"
#include "config.h"
#include "defImage.h"
#include "eraCompat.h"
#include "hookResolver.h"
#include "log.h"
#include "textLayoutCore.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <unordered_map>
#include <utility>

namespace H3FontExtension
{
    // ============================================================
    // 全局状态（仅本翻译单元可见）
    // ============================================================

    static Patcher* gPatcher = nullptr;
    static PatcherInstance* gPluginInstance = nullptr;

    /** @brief 字体名 → 扩展字库映射表（key 为小写字体名，如 "medfont.fnt"） */
    static std::unordered_map<std::string, extFont> gExtFontTable;

    /** @brief 绘制诊断日志开关（H3CN.toml 的 [General].DebugLog，默认关闭） */
    bool gDebugLog = false;

    // ============================================================
    // Section 7: 生命周期 Hook
    // ============================================================

    /**
     * @brief Hook: 字体加载后注入扩展字库
     *
     * 在游戏加载字体后，将对应的 extFont 挂载到 fontExt 上，
     * 并根据扩展字库高度调整字体行高。
     *
     * 字体名匹配规则：小写字体名精确匹配 → 回退到 "medfont.fnt"。
     */
    static font* __stdcall H3Font_Load_Hook(HiHook* h, char* name)
    {
        // 复制到局部缓冲区再小写化，避免原地修改游戏内存中的字体名
        // （若指针指向只读内存将导致访问违例）
        char fntName[64];
        strncpy_s(fntName, name, sizeof(fntName) - 1);
        _strlwr(fntName);

        auto pFont = FASTCALL_1(fontExt*, h->GetDefaultFunc(), fntName);
        if (!pFont)
            return pFont;

        // 窗口子类化在 DDraw 初始化时也会尝试；这里再兜底一次，
        // 兼容字体加载早于/晚于主窗口生命周期的启动顺序。
        chatInput::attachToGameWindow();

        // 精确匹配 → 回退默认字体；不使用 operator[] 以免为未知字体插入空条目
        auto it = gExtFontTable.find(fntName);
        if (it == gExtFontTable.end())
            it = gExtFontTable.find("medfont.fnt");
        if (it == gExtFontTable.end() && !gExtFontTable.empty())
        {
            // 配置未保留 medfont.fnt 时仍不能留下空 ext_data：绘制/测量 Hook
            // 对空扩展字库直接跳过，文字会整体消失。退而使用任一已加载字库。
            it = gExtFontTable.begin();
            logError("字体 %s 无扩展字库配置且无 medfont.fnt 回退，改用 %s 的扩展字库",
                fntName, it->first.c_str());
        }
        if (it == gExtFontTable.end())
        {
            // 未命中：显式清空扩展字段（字体经 operator new 分配、原版构造不初始化
            // 扩展字段，不设置会产生垃圾指针），该字体按原版字形处理
            pFont->ext_data = nullptr;
            pFont->ori_height = pFont->fr.height;
            logError("字体 %s 无扩展字库配置且无 medfont.fnt 回退，按原版字形处理", fntName);
            return pFont;
        }

        pFont->ext_data = &it->second;
        pFont->ori_height = pFont->fr.height;
        // 行高 = max(原始高度, 有效字形高度 + 行间距)
        pFont->fr.height = static_cast<uint8_t>(std::max(static_cast<int>(pFont->fr.height),
            pFont->ext_data->EffectiveHeight() + pFont->ext_data->line_spacing));
        return pFont;
    }

    /**
     * @brief Hook: DirectDraw 初始化后配置渲染后端
     *
     * 根据游戏色深模式（16/32 位）绑定对应的 gGetColor 实现。
     * 同时根据屏幕分辨率计算文本框宽度限制，并清空布局缓存
     * （分辨率/色深变化后旧缓存不再有意义）。
     */
    static void __stdcall Main_DirectDrawInit_Hook(HiHook* h)
    {
        FASTCALL_0(void, h->GetDefaultFunc());

        // 根据游戏的图像模式初始化图像渲染函数指针
        updateBitMode();

        // ERA 共存适配：DDraw 初始化时尝试检测 ERA 是否已挂载（原版环境不执行）
        if (gEraCompatPending)
            onDirectDrawInitEraCompat();

        // 此时游戏主窗口已创建：挂接 IME 消息子类（可重复调用，同一窗口只挂一次）
        chatInput::attachToGameWindow();

        const auto maxWidth = getScreenWidth(gPatcher) - 64 * 2;
        if (gBoxWidthMax < 0)
            gBoxWidthMax = maxWidth;
        else
            gBoxWidthMax = std::clamp(gBoxWidthMax, 256, maxWidth);

        if (gBoxWidthMin < 0)
            gBoxWidthMin = maxWidth;
        else
            gBoxWidthMin = std::clamp(gBoxWidthMin, 256, gBoxWidthMax);
    }

    // ============================================================
    // Section 8: 插件入口
    // ============================================================

    /** @brief 游戏版本名称（按 PE 入口点识别，仅用于日志） */
    static const char* describeGameVersion(uint32_t entryPoint)
    {
        switch (entryPoint)
        {
        case 0x19A0AE: return "RoE 1.0";
        case 0x21A2B4: return "SoD 3.1（中文版）";
        case 0x21A884: return "SoD Complete";
        case 0x21A944: return "SoD（旧版）";
        case 0x21AB84: return "SoD Polish Gold";
        case 0x239C00: return "HotA";
        case EraGameEntryPoint: return "ERA / WoG（h3era.exe / h3era HD.exe）";
        default:       return "未知版本";
        }
    }

    /**
     * @brief 插件初始化入口
     *
     * 执行流程：
     *   1. 获取 Patcher 实例
     *   2. 从插件 DLL 同目录加载 H3CN.toml 配置（字体映射、颜色表、折行规则、宽度限制）
     *   3. 注册所有 Hook（字体加载、文本渲染、布局计算）
     *
     * @param hModule 插件自身模块句柄（DllMain 传入，用于定位配置文件）
     * @param gameEntryPoint 游戏可执行文件 PE 入口点（版本标识，仅用于日志）
     */
    bool init(HMODULE hModule, uint32_t gameEntryPoint)
    {
        // ---------- 初始化日志（插件 DLL 同目录） ----------
        initLog(hModule);
        logInfo("游戏入口点：0x%08X（%s）", gameEntryPoint, describeGameVersion(gameEntryPoint));

#ifndef NDEBUG
        logInfo("插件注入成功（调试构建）");
#endif

        // ---------- 获取 Patcher 实例 ----------
        gPatcher = GetPatcher();
        gPluginInstance = gPatcher->GetInstance("HD.Plugin.H3FontExtension");
        if (!gPluginInstance)
        {
            gPluginInstance = gPatcher->CreateInstance("HD.Plugin.H3FontExtension");
        }
        else
        {
            gPluginInstance->UndoAll();
        }

        // ---------- 运行环境判定（入口点）+ patcher 实例登记 ----------
        initEraCompat(gPluginInstance, gameEntryPoint);

        // ---------- 加载配置文件 ----------
        // 配置文件固定读取插件 DLL 同目录，避免游戏快捷方式工作目录不一致导致读取失败；
        // toml++ 的宽路径重载在 Windows 上以宽字符 API 打开文件，中文路径安全
        wchar_t configPath[MAX_PATH] = {};
        const DWORD pathLen = ::GetModuleFileNameW(hModule, configPath, MAX_PATH);
        if (pathLen > 0 && pathLen < MAX_PATH)
        {
            wchar_t* fileName = ::wcsrchr(configPath, L'\\');
            if (fileName)
            {
                *(fileName + 1) = L'\0';
                // 插件（BinkW32 代理）位于游戏根目录：登记游戏目录，供 PNG 覆盖帧查找
                setSpriteBaseDir(configPath);
                setEraGameDir(configPath);
                ::wcscat_s(configPath, L"H3CN.toml");
            }
        }
        const wchar_t* configFile = (configPath[0] != L'\0') ? configPath : L"H3CN.toml";

        // ---------- 加载配置并应用 ----------
        const pluginConfig config = loadPluginConfig(configFile);

        gTextColorEnabled = config.textColor;
        gDebugLog = config.debugLog;
        gCodePage = config.codePage;
        gBoxWidthMin = config.boxWidthMin;
        gBoxWidthMax = config.boxWidthMax;

        gTextColorMap.clear();
        if (config.textColor)
        {
            for (const auto& [name, rgb] : config.namedColors)
                gTextColorMap.emplace(name, namedColor{ rgb, rgb888ToRgb565(rgb) });
        }

        // ---------- 初始化字符集编码表 ----------
        // 必须在构建字体之前：PreloadCommon 在 extFont 构造期间按当前代码页
        // 预渲染常用字符，依赖已构建的 DBCS 判定/转换表。
        extFont::InitEncodingTables(gCodePage);

        // 构建字体映射表（配置项校验在 loadPluginConfig 完成，此处仅处理系统字体加载失败）
        gExtFontTable.clear();
        for (const fontOptions& font : config.fonts)
        {
            extFont loaded(
                font.face.c_str(),
                font.height,
                font.width,
                font.bold,
                font.antiAlias,
                font.marginLeft,
                font.marginRight,
                font.marginBottom,
                font.lineSpacing,
                font.drawShadow,
                font.originalAscii,
                font.preloadCommon,
                font.fallbackFonts);
            if (!loaded.IsLoaded())
            {
                logError("字体 %s 扩展字库加载失败（系统字体 %s），该条目已跳过",
                    font.name.c_str(), font.face.c_str());
                continue;
            }
            gExtFontTable.insert_or_assign(font.name, std::move(loaded));
        }

        logInfo("配置摘要：%u 个字体映射、%u 个命名颜色；文字颜色 %s；消息框宽度限制 [%d, %d]；代码页 %u",
            static_cast<unsigned>(gExtFontTable.size()),
            static_cast<unsigned>(gTextColorMap.size()),
            gTextColorEnabled ? "开启" : "关闭",
            gBoxWidthMin, gBoxWidthMax,
            static_cast<unsigned>(gCodePage));

        // 无任何可用字体映射时跳过全部 Hook：让游戏保持纯原版渲染，
        // 同时避免字体扩展字段（operator new 分配、原版构造不初始化）成为垃圾指针
        if (gExtFontTable.empty())
        {
            logError("未加载任何字体映射（H3CN.toml 缺失或配置无效），跳过 Hook 安装，游戏维持原版渲染");
            return true;
        }

        // 字体表可能已重建：清空布局缓存避免引用过期字库
        clearLayoutCache();

        // ---------- 注册 Hook ----------

        // 先校验硬编码地址；失败时以唯一签名在主模块中定位，仍失败则跳过全部字体 Hook
        const uintptr_t ddrawInitAddr = resolveBySignature("DDInitGraphics", 0x601AB0,
            "55 8B EC 83 EC 74 A1");
        const uintptr_t fontAllocSite = resolveBySignature("font allocation size",
            0x55B9C0, "53 57 8B CE C7 45 ? ? ? ? ? FF 50 ? 68 60 12 00 00 E8");
        const uintptr_t fontLoadAddr = resolveBySignature("ResourceManager::GetFont", 0x55BAE0,
            "55 8B EC 6A FF 68 50 10 63 00");
        if (!ddrawInitAddr || !fontAllocSite || !fontLoadAddr || !resolveTextHookAddresses())
        {
            logError("关键 Hook 地址解析/入口校验失败，跳过全部字体扩展 Hook，游戏维持原版渲染");
            return true;
        }

        // DDraw 初始化时检测色深模式
        gPluginInstance->WriteHiHook(ddrawInitAddr, SPLICE_, EXTENDED_, FASTCALL_, Main_DirectDrawInit_Hook);

        // 扩展字体内存分配（font → fontExt，+8 字节）：fontAllocSite + 14 为 push imm32，+15 为立即数
        gPluginInstance->WriteDword(fontAllocSite + 15, sizeof(fontExt));

        // 字体加载后挂载扩展字库（__fastcall(const char*)：ECX 传字体名）
        gPluginInstance->WriteHiHook(fontLoadAddr, SPLICE_, EXTENDED_, FASTCALL1, H3Font_Load_Hook);

        // 文本渲染与布局 Hook：所有环境都按原版时序立即安装。
        // 若 ERA 随后挂载并覆盖测量入口，绘制时检测到后再重装到其 Hook 链外层。
        installImmediateTextHooks();
        installMeasureHooks();

        // 中文聊天输入：校验目标版本后包装编辑框 Hook；主窗口在 DDraw 初始化时挂接
        chatInput::initializeGameInput(gPluginInstance, config.chatInput);

        // 采集全部 Hook 入口跳转指令与 wogcn 宽度补丁快照（供 ERA 挂载检测/宽度恢复）
        captureEraCompatSnapshots();

        logInfo("初始化完成：全部文本 Hook 已按原版时序注册%s",
            gEraCompatPending ? "（ERA 兼容将在检测到挂载后激活）" : "");
        return true;
    }

} // namespace H3FontExtension
