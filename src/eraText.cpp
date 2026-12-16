//===----------------------------------------------------------------------===//
// ERA EML 文本规范化：内置颜色名与解析辅助
//===----------------------------------------------------------------------===//

#include "eraText.h"

#include <string>
#include <unordered_map>

namespace H3FontExtension
{
    namespace
    {
        /**
         * @brief 旧版 ERA NameStdColors 的短颜色名
         *
         * 注意：ERA 的 g 是金色（HEROES_GOLD_COLOR_CODE），不是绿色；
         * r 是偏暗的红色。H3CN.toml 的 SoD_SP 配色与此不同，ERA 模式下
         * 必须优先使用这些内置值。
         */
        struct eraShortColor
        {
            const char* name;
            uint32_t argb;
        };

        constexpr eraShortColor kEraShortColors[] = {
            { "r", 0xFFF2223Eu },
            { "g", 0xFFFFE794u },
            { "b", 0xFF0000FFu },
            { "y", 0xFFFFFF00u },
            { "w", 0xFFFFFFFFu },
            { "o", 0xFFFFA500u },
            { "p", 0xFF800080u },
            { "a", 0xFF00FFFFu },
        };
    }

    bool findEraNamedColor(const char* name, std::size_t len, uint32_t& argb)
    {
        if (!name || len != 1)
            return false;

        for (const eraShortColor& entry : kEraShortColors)
        {
            if (equalsIgnoreCaseAscii(name, entry.name, 1))
            {
                argb = entry.argb;
                return true;
            }
        }
        return false;
    }

    namespace
    {
        /** @brief ERA NameColor API 动态注册的颜色表（key 为 ASCII 小写色名） */
        std::unordered_map<std::string, uint32_t> gEraDynamicColors;
    }

    void registerEraDynamicColor(const char* name, uint32_t argb)
    {
        if (!name || !*name)
            return;

        std::string key(name);
        for (char& c : key)
        {
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        }
        gEraDynamicColors[key] = argb;
    }

    bool findEraDynamicColor(const char* name, std::size_t len, uint32_t& argb)
    {
        if (!name || len == 0)
            return false;

        std::string key(name, len);
        for (char& c : key)
        {
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        }
        const auto it = gEraDynamicColors.find(key);
        if (it == gEraDynamicColors.end())
            return false;
        argb = it->second;
        return true;
    }

} // namespace H3FontExtension
