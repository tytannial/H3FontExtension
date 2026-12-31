//===----------------------------------------------------------------------===//
// 配置加载：H3CN.toml 的结构定义与解析入口
//
// 解析与游戏解耦（仅依赖 toml++ / 日志），可被测试单独引用。
//===----------------------------------------------------------------------===//

#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace H3FontExtension
{
    /** @brief 单个字体映射配置（H3CN.toml 的 [[Fonts]] 条目） */
    struct fontOptions
    {
        std::string name;            ///< 游戏字体名（已小写，如 "medfont.fnt"）
        std::string face;            ///< 系统字体名（UTF-8，如 "SimSun"/"微软雅黑"）
        int height = 0;              ///< 字号（em 像素高度）
        int width = 0;               ///< 字形渲染宽度（像素）
        bool bold = false;           ///< 是否加粗
        bool antiAlias = true;       ///< 是否启用抗锯齿
        int marginLeft = 1;          ///< 左边距
        int marginRight = 0;         ///< 右边距
        int marginBottom = 0;        ///< 底部边距
        int lineSpacing = 0;         ///< 行间距
        bool drawShadow = true;      ///< 是否绘制阴影
        bool originalAscii = true;   ///< ASCII 是否使用原版 .fnt 位图
        bool preloadCommon = false;  ///< 是否预渲染常用字符
        std::vector<std::string> fallbackFonts; ///< 主字体缺字时依次尝试的回退字体
    };

    /** @brief 插件运行时配置（H3CN.toml） */
    struct pluginConfig
    {
        bool textColor = true;       ///< [General].TextColor 文本颜色开关
        bool debugLog = false;       ///< [General].DebugLog 绘制诊断日志开关
        bool chatInput = true;       ///< [General].ChatInput IME 中文聊天输入开关
        uint32_t codePage = 0;       ///< [General].CodePage（0 = 系统 ANSI GetACP）
        int boxWidthMin = 0;         ///< [MessageBox].BoxWidthMin
        int boxWidthMax = -1;        ///< [MessageBox].BoxWidthMax
        std::vector<fontOptions> fonts;                            ///< [[Fonts]] 映射表
        std::vector<std::pair<std::string, uint32_t>> namedColors; ///< [TextColor]（键已小写，值 0xRRGGBB）
    };

    /**
     * @brief 读取并解析 H3CN.toml
     *
     * 解析失败（文件缺失/语法错误）时记录日志并返回默认配置
     * （默认配置的 fonts 为空，由调用方决定是否跳过 Hook 安装）。
     *
     * @param path 配置文件完整路径（宽字符，允许中文路径）
     */
    pluginConfig loadPluginConfig(const wchar_t* path);

} // namespace H3FontExtension
