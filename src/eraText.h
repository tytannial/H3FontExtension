//===----------------------------------------------------------------------===//
// ERA EML 文本规范化
//
// 将 ERA Rainbow 的文本标记（含状态栈、原生 {} 高亮、{~} 关闭标签）
// 转换为本插件布局核心可解析的显式状态标签：
//   - {~RRGGBBAA} / {~RRGGBBAA align=center}
//   - {~text align=...}（默认颜色时的对齐状态）
//   - }（恢复默认颜色与默认对齐）
//
// 规范化后标签不再依赖嵌套状态，布局核心只需维护当前颜色与对齐。
// 颜色名解析优先匹配 ERA 内置短名，其余交给调用方提供的查表回调。
//===----------------------------------------------------------------------===//

#pragma once

#include "H3FontExtension.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace H3FontExtension
{
    /** @brief ERA 文本颜色（RGB888 + alpha；isDefault 表示使用游戏默认调色板颜色） */
    struct eraTextColor
    {
        uint32_t rgb = 0;
        uint8_t alpha = 255;
        bool isDefault = true;

        bool operator==(const eraTextColor& other) const
        {
            return rgb == other.rgb && alpha == other.alpha && isDefault == other.isDefault;
        }
    };

    /** @brief ERA 文本解析状态（当前颜色与水平对齐） */
    struct eraTextState
    {
        eraTextColor color;
        int align = -1; ///< font::EJustify 水平对齐；-1 = 跟随游戏传入的对齐参数

        bool operator==(const eraTextState& other) const
        {
            return color == other.color && align == other.align;
        }
    };

    /** @brief 查找 ERA 内置颜色名（短名 r/g/b/y/w/o/p/a），命中返回 ARGB */
    bool findEraNamedColor(const char* name, std::size_t len, uint32_t& argb);

    /** @brief 记录通过 ERA NameColor API 动态注册的颜色（后注册覆盖先注册） */
    void registerEraDynamicColor(const char* name, uint32_t argb);

    /** @brief 查找 ERA NameColor API 动态注册的颜色（大小写不敏感） */
    bool findEraDynamicColor(const char* name, std::size_t len, uint32_t& argb);

    /**
     * @brief 解析 ERA 颜色 token（颜色名或十六进制）
     *
     * 规则与旧版 ERA HandleColorTag 一致：
     *   - 先查内置短名；
     *   - 再按十六进制解析（1..8 位）：长度 < 7 视为不透明 RGB，
     *     长度 >= 7 时末字节为 alpha，其余为 RRGGBB（RRGGBBAA）；
     *   - 最后尝试调用方提供的 H3CN 命名颜色表（兼容 SoD_SP 扩展名）；
     *   - 均失败时输出保持 isDefault = true。
     *
     * @param token      颜色 token（不含空格）
     * @param len        token 长度
     * @param lookupName H3CN 命名颜色回调查找（可为空）
     * @param out        [out] 解析结果
     */
    template<typename NameLookup>
    inline void parseEraColorToken(const char* token, std::size_t len,
        NameLookup&& lookupName, eraTextColor& out)
    {
        out = eraTextColor{};
        if (!token || len == 0)
            return;

        uint32_t argb = 0;
        // ERA NameColor API 动态注册的颜色优先级最高（可覆盖标准色名）
        if (findEraDynamicColor(token, len, argb))
        {
            out.rgb = argb & 0xFFFFFFu;
            out.alpha = static_cast<uint8_t>(argb >> 24);
            out.isDefault = false;
            return;
        }
        if (findEraNamedColor(token, len, argb))
        {
            out.rgb = argb & 0xFFFFFFu;
            out.alpha = static_cast<uint8_t>(argb >> 24);
            out.isDefault = false;
            return;
        }

        // 兼容旧 H3CN 的 #RRGGBB 写法（ERA 本身不认前缀 '#'）
        const char* digits = token;
        std::size_t digitsLen = len;
        if (digitsLen > 0 && digits[0] == '#')
        {
            ++digits;
            --digitsLen;
        }

        if (digitsLen >= 1 && digitsLen <= 8)
        {
            uint32_t value = 0;
            bool valid = true;
            for (std::size_t i = 0; i < digitsLen; ++i)
            {
                const char c = digits[i];
                uint32_t digit;
                if (c >= '0' && c <= '9')
                    digit = static_cast<uint32_t>(c - '0');
                else if (c >= 'a' && c <= 'f')
                    digit = static_cast<uint32_t>(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F')
                    digit = static_cast<uint32_t>(c - 'A' + 10);
                else
                {
                    valid = false;
                    break;
                }
                value = (value << 4) | digit;
            }

            if (valid)
            {
                if (digitsLen < 7)
                {
                    out.rgb = value & 0xFFFFFFu;
                    out.alpha = 255;
                }
                else
                {
                    out.rgb = (value >> 8) & 0xFFFFFFu;
                    out.alpha = static_cast<uint8_t>(value & 0xFFu);
                }
                out.isDefault = false;
                return;
            }
        }

        uint32_t rgb = 0;
        if (lookupName(token, len, rgb))
        {
            out.rgb = rgb & 0xFFFFFFu;
            out.alpha = 255;
            out.isDefault = false;
        }
    }

    /**
     * @brief 将 ERA EML 文本规范化为显式状态标签
     *
     * 状态栈、原生 {}、{~}、{~text}、颜色与对齐标签均按旧版 ERA Rainbow
     * 语义解析；跨换行与块级内嵌图片保持颜色/对齐状态（通过插入状态标签）。
     * 图片标签原样保留，交由布局核心处理。
     *
     * @param src                原始文本（以 '\0' 结尾）
     * @param out                [out] 规范化后的文本
     * @param lookupName         H3CN 命名颜色回调（见 parseEraColorToken）
     * @param oldClosingBracketOpt ERA Text.OldClosingBracketOpt 语义
     */
    template<typename NameLookup>
    inline void normalizeEraMarkup(const char* src, std::string& out,
        NameLookup&& lookupName, bool oldClosingBracketOpt = false)
    {
        out.clear();
        if (!src || !*src)
            return;

        const auto alignName = [](int align) -> const char*
        {
            switch (align)
            {
            case 0: return "left";
            case 1: return "center";
            case 2: return "right";
            default: return nullptr;
            }
        };

        const auto appendStateTag = [&](const eraTextState& state)
        {
            if (state.color.isDefault)
            {
                if (state.align < 0)
                {
                    out.push_back('}');
                }
                else
                {
                    out += "{~text align=";
                    out += alignName(state.align);
                    out.push_back('}');
                }
                return;
            }

            static const char hexDigits[] = "0123456789ABCDEF";
            // 输出 RRGGBBAA，与 ERA Color32ToCode 的 8 位写法一致
            const uint32_t rrggbbaa = (state.color.rgb << 8) | state.color.alpha;
            out += "{~";
            for (int shift = 28; shift >= 0; shift -= 4)
                out.push_back(hexDigits[(rrggbbaa >> shift) & 0xF]);

            if (state.align >= 0)
            {
                out += " align=";
                out += alignName(state.align);
            }
            out.push_back('}');
        };

        std::vector<eraTextState> stack;
        eraTextState state;
        // ERA 的行首空格会保留；布局核心在空行首会丢弃空格，这里先放一个
        // 零宽状态标签，使后续行首空格有“行内容”可依附。
        appendStateTag(state);

        const auto pushState = [&]()
        {
            stack.push_back(state);
        };
        const auto popState = [&]()
        {
            if (oldClosingBracketOpt)
                stack.clear();
            if (stack.empty())
                state = eraTextState{};
            else
            {
                state = stack.back();
                stack.pop_back();
            }
        };

        const auto applyColorAttr = [&](const char* value, std::size_t valueLen)
        {
            parseEraColorToken(value, valueLen, lookupName, state.color);
        };
        const auto applyAlignAttr = [&](const char* attrs, std::size_t attrsLen)
        {
            const char* value = nullptr;
            std::size_t valueLen = 0;
            if (findEmlAttr(attrs, attrsLen, "align", 5, value, valueLen))
            {
                const int align = parseAlignAttrValue(value, valueLen);
                if (align >= 0)
                    state.align = align;
            }
        };

        const char* s = src;
        while (*s)
        {
            const uint8_t code = static_cast<uint8_t>(*s);

            // 双字节字符整体拷贝，避免尾字节恰为 '{' / '}' 被误识别为标签
            if (!isSingleByte(code))
            {
                const uint8_t nextCode = static_cast<uint8_t>(s[1]);
                if (isDBCSLeadByte(code, nextCode))
                {
                    out.push_back(s[0]);
                    out.push_back(s[1]);
                    s += 2;
                    continue;
                }
            }

            if (code == '\n')
            {
                out.push_back('\n');
                ++s;
                // ERA 的颜色/对齐状态跨显式换行延续；布局核心在换行处会重置，
                // 所以这里补一个显式状态标签（默认状态也补 }，以保留行首空格）。
                appendStateTag(state);
                continue;
            }

            if (code == '{')
            {
                if (s[1] == '~')
                {
                    const char* const contentStart = s + 2;
                    const char* tagEnd = contentStart;
                    while (*tagEnd && *tagEnd != '}')
                        ++tagEnd;
                    const std::size_t contentLen = static_cast<std::size_t>(tagEnd - contentStart);

                    // 内嵌图片标签：不改变颜色/对齐状态，原样保留
                    if (contentLen > 0 && contentStart[0] == '>')
                    {
                        const char* const tagAfter = (*tagEnd == '}') ? (tagEnd + 1) : tagEnd;
                        out.append(s, static_cast<std::size_t>(tagAfter - s));

                        inlineImageSpec spec;
                        const bool isBlock = parseInlineImageTag(contentStart, contentLen, spec) && spec.isBlock;
                        s = tagAfter;
                        if (isBlock && *s != '\0' && *s != '\n')
                        {
                            // 布局核心处理块级图片后会清空跨行状态，补发当前状态
                            // （默认状态也补 }，保证图片后的行首空格不被丢弃）
                            appendStateTag(state);
                        }
                        continue;
                    }

                    // 标签名：读到空格（不含后续属性）
                    const char* tokenEnd = contentStart;
                    while (tokenEnd < tagEnd && *tokenEnd != ' ')
                        ++tokenEnd;
                    const std::size_t tokenLen = static_cast<std::size_t>(tokenEnd - contentStart);
                    const char* const attrs = tokenEnd;
                    const std::size_t attrsLen = static_cast<std::size_t>(tagEnd - tokenEnd);

                    const bool consume = (*tagEnd == '}');
                    s = consume ? (tagEnd + 1) : tagEnd;

                    if (tokenLen == 0)
                    {
                        // {~} / {~ ...}: 关闭最近打开的属性块
                        popState();
                        appendStateTag(state);
                        continue;
                    }

                    pushState();
                    if (tokenLen == 4 && std::memcmp(contentStart, "text", 4) == 0)
                    {
                        const char* value = nullptr;
                        std::size_t valueLen = 0;
                        if (findEmlAttr(attrs, attrsLen, "color", 5, value, valueLen))
                            applyColorAttr(value, valueLen);
                    }
                    else
                    {
                        applyColorAttr(contentStart, tokenLen);
                    }
                    applyAlignAttr(attrs, attrsLen);
                    appendStateTag(state);
                    continue;
                }

                // 原生 '{'：ERA 语义为进入金色高亮，并压入当前状态
                pushState();
                state.color.rgb = 0xFFE794u;
                state.color.alpha = 255;
                state.color.isDefault = false;
                appendStateTag(state);
                ++s;
                continue;
            }

            if (code == '}')
            {
                popState();
                appendStateTag(state);
                ++s;
                continue;
            }

            out.push_back(*s++);
        }
    }

} // namespace H3FontExtension
