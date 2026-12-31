//===----------------------------------------------------------------------===//
// 配置加载：H3CN.toml 解析实现（toml++）
//===----------------------------------------------------------------------===//

#include "config.h"

#include "emlParser.h"
#include "log.h"

#include <toml++/toml.hpp>

#include <algorithm>
#include <cctype>
#include <exception>

namespace H3FontExtension
{
    namespace
    {
        /** @brief 字形边长上限（防异常配置撑爆字形池） */
        constexpr int MaxGlyphSize = 64;

        /** @brief 未配置 FallbackFonts 时的默认回退链（覆盖简繁中文/日文/韩文） */
        const std::vector<std::string>& defaultFallbackFonts()
        {
            static const std::vector<std::string> fonts = {
                "Microsoft YaHei",
                "Microsoft JhengHei",
                "MS Gothic",
                "Malgun Gothic",
                "MingLiU",
                "SimSun",
                "Arial Unicode MS",
            };
            return fonts;
        }
    }

    pluginConfig loadPluginConfig(const wchar_t* path)
    {
        pluginConfig cfg;

        try
        {
            auto config = toml::parse_file(path);

            // 字体映射：[[Fonts]]，每个条目定义游戏字体名与扩展字库的对应关系
            if (const auto fontsNode = config["Fonts"]; fontsNode.is_array())
            {
                for (const auto& item : *fontsNode.as_array())
                {
                    const auto* fontCfg = item.as_table();
                    if (!fontCfg)
                        continue;

                    fontOptions font;
                    font.name = (*fontCfg)["Name"].value_or(std::string{});
                    font.face = (*fontCfg)["ExtFont"].value_or(std::string{});

                    // 字体名小写化（匹配规则）；跳过无效条目
                    for (char& c : font.name)
                        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
                    if (font.name.empty())
                        continue;

                    // 参数校验与钳制：字形边长上限 64 像素，边距非负
                    font.height = std::clamp((*fontCfg)["Height"].value_or(0), 0, MaxGlyphSize);
                    font.width = std::clamp((*fontCfg)["Width"].value_or(0), 0, MaxGlyphSize);
                    if (font.height <= 0 || font.width <= 0)
                    {
                        logError("字体 %s 的 Height/Width 无效（%d×%d），该条目已跳过",
                            font.name.c_str(), font.height, font.width);
                        continue;
                    }

                    font.bold = (*fontCfg)["Bold"].value_or(false);
                    font.antiAlias = (*fontCfg)["AntiAlias"].value_or(true);
                    font.marginLeft = std::max((*fontCfg)["MarginLeft"].value_or(1), 0);
                    font.marginRight = std::max((*fontCfg)["MarginRight"].value_or(0), 0);
                    font.marginBottom = std::max((*fontCfg)["MarginBottom"].value_or(0), 0);
                    font.lineSpacing = std::max((*fontCfg)["LineSpacing"].value_or(0), 0);
                    font.drawShadow = (*fontCfg)["DrawShadow"].value_or(true);
                    font.originalAscii = (*fontCfg)["OriginalAscii"].value_or(true);
                    font.preloadCommon = (*fontCfg)["PreloadCommon"].value_or(false);

                    // 缺字回退链：未配置时使用默认列表；显式配置空数组表示关闭回退
                    font.fallbackFonts = defaultFallbackFonts();
                    if (const auto* fallbackArray = (*fontCfg)["FallbackFonts"].as_array())
                    {
                        font.fallbackFonts.clear();
                        for (const auto& fallbackItem : *fallbackArray)
                        {
                            if (const auto fallback = fallbackItem.value<std::string>())
                                font.fallbackFonts.push_back(*fallback);
                        }
                    }
                    cfg.fonts.push_back(std::move(font));
                }
            }

            // 通用配置：[General]
            cfg.textColor = config["General"]["TextColor"].value_or(true);
            cfg.debugLog = config["General"]["DebugLog"].value_or(false);
            cfg.chatInput = config["General"]["ChatInput"].value_or(true);

            // 字符集代码页：0 或无效值 = 系统 ANSI（GetACP，由 InitEncodingTables 解析）
            const int codePage = config["General"]["CodePage"].value_or(0);
            cfg.codePage = (codePage > 0) ? static_cast<uint32_t>(codePage) : 0;

            // 命名颜色：[TextColor]，键统一小写（颜色码大小写不敏感）
            if (const auto colorNode = config["TextColor"]; colorNode.is_table())
            {
                for (const auto& [key, value] : *colorNode.as_table())
                {
                    if (const auto c = value.value<int32_t>())
                    {
                        const uint32_t rgb = static_cast<uint32_t>(*c) & 0xFFFFFF;
                        std::string colorKey(key);
                        for (char& ch : colorKey)
                            ch = asciiToLower(ch);
                        cfg.namedColors.emplace_back(std::move(colorKey), rgb);
                    }
                }
            }

            // 消息框宽度限制：[MessageBox]
            cfg.boxWidthMin = config["MessageBox"]["BoxWidthMin"].value_or(0);
            cfg.boxWidthMax = config["MessageBox"]["BoxWidthMax"].value_or(-1);
        }
        catch (const std::exception& e)
        {
            logError("H3CN.toml 配置加载失败：%s", e.what());
        }

        return cfg;
    }

} // namespace H3FontExtension
