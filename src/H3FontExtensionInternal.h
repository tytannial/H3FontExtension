#pragma once

#include "H3FontExtension.h"

namespace H3FontExtension
{
    // ============================================================
    // 跨翻译单元共享状态（定义位于各 .cpp）
    // ============================================================

    /** @brief 绑定当前色深的调色板取色函数（textLayout.cpp 定义，DDraw 初始化后更新） */
    extern uint32_t(__fastcall* gGetColor)(const TPalette16& palette, int colorIdx);

    /** @brief 当前色深模式：-1 = 尚未判定，0 = 16 位，1 = 32 位 */
    extern int gBitMode;

    /** @brief 是否启用文本颜色功能 */
    extern bool gTextColorEnabled;

    /** @brief 命名颜色条目（加载配置时预转换两种色深，渲染期零转换开销） */
    struct namedColor
    {
        uint32_t rgb888; ///< 32 位色深格式
        uint16_t  rgb565; ///< 16 位色深格式
    };

    /** @brief 命名颜色映射表（从配置文件加载；仅在布局缓存未命中的拆行/预处理阶段查询） */
    extern std::unordered_map<std::string, namedColor> gTextColorMap;

    /** @brief 文本框最小宽度限制 */
    extern int gBoxWidthMin;

    /** @brief 文本框最大宽度限制 */
    extern int gBoxWidthMax;

    // ============================================================
    // textLayout.cpp 导出
    // ============================================================

    /** @brief 清空布局缓存（分辨率/色深切换、字体表重建时调用） */
    void clearLayoutCache();

    /** @brief 检测并更新色深模式（16/32 位） */
    void updateBitMode();

    /** @brief 是否启用绘制诊断日志（H3CN.toml 的 [General].DebugLog，默认关闭） */
    extern bool gDebugLog;

    /**
     * @brief 获取文本的预处理布局（缓存命中则零解析，未命中则构建并填充缓存）
     */
    const std::vector<cleanLine>& getOrCreateLayout(fontExt* pFont, const char* szText, int iBoxWidth,
        uint32_t defaultColor, uint32_t highlightColor, bool is32bit);

    // ============================================================
    // Hook 入口（DIRECT_ 模式：签名与游戏原始函数完全一致，无 HiHook* 首参；
    // 自由函数以 __fastcall + dummy edx 等价 __thiscall（MSVC 限制），
    // 由 init / ensureEraCompatibility 注册）
    // ============================================================

    /** @brief Hook: 在指定矩形区域内绘制多行文本（textRender.cpp） */
    void __fastcall H3Font_DrawText(fontExt* pFont, void* /*edx*/, const char* szText, Bitmap16Bit* pPcx,
        int iX, int iY, int iBoxWidth, int iBoxHeight,
        uint32_t uColorIdx, uint32_t uAlignFlags, int iFontStyle);

    /** @brief Hook: 将文本拆分为多行（textLayout.cpp） */
    void __fastcall H3Font_SplitTextIntoLines(fontExt* pFont, void* /*edx*/, const char* szText,
        const int iBoxWidth, exe_vector<exe_string>& lines);
    /** @brief Hook: 计算文本中最长单词的宽度（textLayout.cpp） */
    int __fastcall H3Font_GetWordWidth(fontExt* pFont, void* /*edx*/, const char* szText);
    /** @brief Hook: 计算文本换行后的最大行宽（textLayout.cpp） */
    int __fastcall H3Font_GetLineWrapWidth(fontExt* pFont, void* /*edx*/, const char* szText, int iBoxWidth);
    /** @brief Hook: 计算文本在指定宽度下的总行数（textLayout.cpp） */
    int __fastcall H3Font_GetLineCount(fontExt* pFont, void* /*edx*/, const char* szText, int iBoxWidth);
    /** @brief Hook: 计算文本首行的像素宽度（textLayout.cpp） */
    int __fastcall H3Font_LineWidth(fontExt* pFont, void* /*edx*/, const char* szText);
    /** @brief Hook: 计算文本中最长行的像素宽度（textLayout.cpp） */
    int __fastcall H3Font_GetLineWidth(fontExt* pFont, void* /*edx*/, const char* szText);
    /** @brief Hook: 计算字符串的总像素宽度（textLayout.cpp） */
    int __fastcall H3Font_GetStringWidth(fontExt* pFont, void* /*edx*/, const char* szText);
    /** @brief Hook: 单字节字符宽度查询（GBK 感知状态机，textLayout.cpp） */
    int __fastcall H3Font_GetCharacterWidth(fontExt* pFont, void* /*edx*/, uint8_t currChar);

} // namespace H3FontExtension
