//===----------------------------------------------------------------------===//
// EML 标签解析（纯函数，与游戏/字体实现解耦）
//
// 覆盖颜色码、{~text align/color} 复合标签、{~>...} 内嵌 DEF 图片标签；
// 供布局核心（textLayoutCore.h）、生产实现（textLayout.cpp）与测试复用。
//===----------------------------------------------------------------------===//

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace H3FontExtension
{
    /** @brief EML 内嵌图片垂直对齐（valign 属性） */
    enum class imageVAlign : uint8_t {
        Middle = 0, ///< 默认：行内居中
        Top,        ///< valign=top
        Bottom      ///< valign=bottom
    };

    /**
     * @brief EML 内嵌图片标签（{~>...}）的解析结果
     *
     * 语法（与 ERA Rainbow 一致）：
     *   {~>DefName[:group:frame] [block] [mirror] [valign=top|middle|bottom]
     *      [from-y=N] [height=N] [offset-y=N]}
     * 单参数 :frame；双参数 :group:frame。
     */
    struct inlineImageSpec
    {
        std::string defName;                          ///< DEF 资源名
        int group = 0;                                ///< 帧组索引
        int frame = 0;                                ///< 帧索引
        bool isBlock = false;                         ///< block 属性：块级图片（独占行，逐行切片）
        bool mirror = false;                          ///< mirror 属性：水平镜像
        int fromY = 0;                                ///< from-y 属性：块级切片起始 Y
        int sliceHeight = -1;                         ///< height 属性：块级切片高度（-1 = 帧高）
        int offsetY = 0;                              ///< offset-y 属性：垂直偏移
        bool hasOffsetY = false;                      ///< 是否显式指定 offset-y
        imageVAlign valign = imageVAlign::Middle;     ///< valign 属性
    };

    /** @brief 不受 locale 影响的 ASCII 小写转换 */
    inline char asciiToLower(char c)
    {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    }

    /** @brief 大小写不敏感的 ASCII 定长比较 */
    inline bool equalsIgnoreCaseAscii(const char* lhs, const char* rhs, std::size_t len)
    {
        for (std::size_t i = 0; i < len; ++i)
        {
            if (asciiToLower(lhs[i]) != asciiToLower(rhs[i]))
                return false;
        }
        return true;
    }

    /**
     * @brief 解析十六进制颜色码（支持 6 位 RRGGBB / 8 位 RRGGBBAA，可带 '#' 前缀）
     *
     * ERA/原版语法中 8 位写法为 RRGGBBAA（如 {~FF000080}），本函数仅取 RGB 通道，
     * 忽略 alpha（16 位色深渲染无透明度概念）。
     *
     * @param code 颜色码文本（不含 '~'）
     * @param len  文本长度
     * @param rgb  [out] 解析出的 0xRRGGBB
     * @return 是否为合法的十六进制颜色码
     */
    inline bool parseHexColorCode(const char* code, std::size_t len, uint32_t& rgb)
    {
        if (len > 0 && code[0] == '#')
        {
            ++code;
            --len;
        }

        if (len != 6 && len != 8)
            return false;

        uint32_t value = 0;
        for (std::size_t i = 0; i < len; ++i)
        {
            const char c = code[i];
            uint32_t digit;
            if (c >= '0' && c <= '9')
                digit = static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f')
                digit = static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                digit = static_cast<uint32_t>(c - 'A' + 10);
            else
                return false;
            value = (value << 4) | digit;
        }

        rgb = (len == 8) ? (value >> 8) : value; // RRGGBBAA → RRGGBB
        return true;
    }

    /**
     * @brief 在 EML 属性串中查找指定键的值
     *
     * 属性语法：key=value 或 key="quoted value"，以空格分隔。
     * 例：{"color=Red align=center"} 中查找 "color" 得到 "Red"。
     *
     * @param attrs    属性串起始（标签名之后）
     * @param len      属性串长度
     * @param key      要查找的键（ASCII，大小写不敏感）
     * @param keyLen   键长度
     * @param value    [out] 值起始指针（不含引号）
     * @param valueLen [out] 值长度
     * @return 是否找到该键
     */
    inline bool findEmlAttr(const char* attrs, std::size_t len,
        const char* key, std::size_t keyLen,
        const char*& value, std::size_t& valueLen)
    {
        std::size_t i = 0;
        while (i < len)
        {
            while (i < len && attrs[i] == ' ')
                ++i;
            if (i >= len)
                break;

            const std::size_t keyStart = i;
            while (i < len && attrs[i] != '=' && attrs[i] != ' ')
                ++i;

            if (i >= len || attrs[i] != '=')
            {
                // 无 '=' 的裸词：已由内层循环推进，防呆兜底
                if (i == keyStart)
                    ++i;
                continue;
            }

            const std::size_t curKeyLen = i - keyStart;
            ++i; // 跳过 '='

            const char* val;
            std::size_t vLen;
            if (i < len && attrs[i] == '"')
            {
                ++i;
                val = attrs + i;
                while (i < len && attrs[i] != '"')
                    ++i;
                vLen = static_cast<std::size_t>(attrs + i - val);
                if (i < len)
                    ++i; // 跳过收尾引号
            }
            else
            {
                val = attrs + i;
                while (i < len && attrs[i] != ' ')
                    ++i;
                vLen = static_cast<std::size_t>(attrs + i - val);
            }

            if (curKeyLen == keyLen && equalsIgnoreCaseAscii(attrs + keyStart, key, keyLen))
            {
                value = val;
                valueLen = vLen;
                return true;
            }
        }
        return false;
    }

    /** @brief 判断颜色码文本是否为 EML 复合标签 {~text ...} */
    inline bool isEmlTextTag(const char* code, std::size_t len)
    {
        return len >= 4 && equalsIgnoreCaseAscii(code, "text", 4) &&
            (len == 4 || code[4] == ' ');
    }

    /**
     * @brief EML align 属性值（left/center/right，大小写不敏感）
     *
     * @return 对齐枚举值（与游戏 font::EJustify 前三个值一致：left=0/center=1/right=2）；
     *         无/非法返回 -1
     */
    inline int parseAlignAttrValue(const char* value, std::size_t valueLen)
    {
        if (valueLen == 4 && equalsIgnoreCaseAscii(value, "left", 4))
            return 0; // font::LEFT_JUSTIFIED
        if (valueLen == 6 && equalsIgnoreCaseAscii(value, "center", 6))
            return 1; // font::CENTER_JUSTIFIED
        if (valueLen == 5 && equalsIgnoreCaseAscii(value, "right", 5))
            return 2; // font::RIGHT_JUSTIFIED
        return -1;
    }

    /**
     * @brief 提取 EML 标签内容（"{~" 之后、'}' 之前）的 align 属性
     *
     * 与 ERA 一致：align 属性对颜色标签（{~red align=center}）与复合标签
     * （{~text color=Red align=center}）均生效。
     *
     * @return 对齐枚举值（左/中/右 = 0/1/2）；标签不含 align 属性返回 -1
     */
    inline int parseEmlAlign(const char* code, std::size_t len)
    {
        const char* value = nullptr;
        std::size_t valueLen = 0;
        if (!findEmlAttr(code, len, "align", 5, value, valueLen))
            return -1;
        return parseAlignAttrValue(value, valueLen);
    }

    /**
     * @brief 提取颜色码透明度（RRGGBBAA 的 AA；其它写法返回 255）
     *
     * 支持普通颜色标签与 EML {~text color=...} 的 color 属性；
     * 命名颜色/6 位十六进制/7 位写法均视为不透明。
     *
     * @param code 颜色码内容（不含 "{~" 与 "}"）
     * @param len  内容长度
     * @return 0..255 的 alpha
     */
    inline uint8_t colorCodeAlpha(const char* code, std::size_t len)
    {
        if (!code || len == 0)
            return 255;

        const char* value = code;
        std::size_t valueLen = len;
        if (isEmlTextTag(code, len))
        {
            const char* attrValue = nullptr;
            std::size_t attrLen = 0;
            if (!findEmlAttr(code + 4, len - 4, "color", 5, attrValue, attrLen))
                return 255;
            value = attrValue;
            valueLen = attrLen;
        }

        std::size_t tokenLen = 0;
        while (tokenLen < valueLen && value[tokenLen] != ' ')
            ++tokenLen;
        if (tokenLen > 0 && value[0] == '#')
        {
            ++value;
            --tokenLen;
        }
        if (tokenLen != 8)
            return 255;

        uint8_t digits[8];
        for (int i = 0; i < 8; ++i)
        {
            const char c = value[i];
            if (c >= '0' && c <= '9')
                digits[i] = static_cast<uint8_t>(c - '0');
            else if (c >= 'a' && c <= 'f')
                digits[i] = static_cast<uint8_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                digits[i] = static_cast<uint8_t>(c - 'A' + 10);
            else
                return 255;
        }
        return static_cast<uint8_t>((digits[6] << 4) | digits[7]);
    }

    /** @brief 首个 token 长度（空格为界）：ERA EML 中色名/十六进制颜色后可直接跟属性 */
    inline std::size_t firstTokenLength(const char* code, std::size_t len)
    {
        std::size_t n = 0;
        while (n < len && code[n] != ' ')
            ++n;
        return n;
    }

    /** @brief 解析简单十进制整数（可带负号）；失败时 value 不变并返回 false */
    inline bool parseIntValue(const char*& p, const char* end, int& value)
    {
        bool negative = false;
        if (p < end && *p == '-')
        {
            negative = true;
            ++p;
        }
        if (p >= end || *p < '0' || *p > '9')
            return false;

        int v = 0;
        while (p < end && *p >= '0' && *p <= '9')
        {
            v = v * 10 + (*p - '0');
            ++p;
        }
        value = negative ? -v : v;
        return true;
    }

    /**
     * @brief 检测 EML 属性串中是否存在指定键/裸词标志（如 block、mirror）
     *
     * ERA 语义：键存在即为真（无论是否带 =value）。
     */
    inline bool hasEmlFlag(const char* attrs, std::size_t len, const char* flag, std::size_t flagLen)
    {
        std::size_t i = 0;
        while (i < len)
        {
            while (i < len && attrs[i] == ' ')
                ++i;
            if (i >= len)
                break;

            const std::size_t start = i;
            while (i < len && attrs[i] != ' ' && attrs[i] != '=')
                ++i;

            if (i - start == flagLen && equalsIgnoreCaseAscii(attrs + start, flag, flagLen))
                return true;

            // 跳过该属性的值
            if (i < len && attrs[i] == '=')
            {
                ++i;
                if (i < len && attrs[i] == '"')
                {
                    ++i;
                    while (i < len && attrs[i] != '"')
                        ++i;
                    if (i < len)
                        ++i;
                }
                else
                {
                    while (i < len && attrs[i] != ' ')
                        ++i;
                }
            }
        }
        return false;
    }

    /**
     * @brief 解析 EML 内嵌图片标签（{~>...} 中 '>' 起始的内容）
     *
     * 语法（与 ERA Rainbow 一致）：
     *   DefName[:frame] / DefName[:group:frame] [block] [mirror]
     *   [valign=top|middle|bottom] [from-y=N] [height=N] [offset-y=N]
     *
     * @param code 标签内容（首个字符必须是 '>'）
     * @param len  长度
     * @param spec [out] 解析结果
     * @return 解析是否成功（DEF 名非空）
     */
    inline bool parseInlineImageTag(const char* code, std::size_t len, inlineImageSpec& spec)
    {
        if (len < 2 || code[0] != '>')
            return false;

        const char* p = code + 1;
        const char* const end = code + len;

        // ---- DEF 名：引号包裹或读到 ':' / ' ' / 结束 ----
        std::string name;
        if (p < end && *p == '"')
        {
            ++p;
            while (p < end && *p != '"')
                name.push_back(*p++);
            if (p < end)
                ++p; // 跳过收尾引号
        }
        else
        {
            while (p < end && *p != ':' && *p != ' ')
                name.push_back(*p++);
        }
        if (name.empty())
            return false;
        spec.defName = std::move(name);

        // ---- 可选 :frame 或 :group:frame ----
        int first = -1;
        int second = -1;
        if (p < end && *p == ':')
        {
            ++p;
            parseIntValue(p, end, first);
            if (p < end && *p == ':')
            {
                ++p;
                if (!parseIntValue(p, end, second))
                    second = 0; // ERA ReadEmlIntValue 默认值 0
            }
        }
        if (second >= 0)
        {
            spec.group = (first >= 0) ? first : 0;
            spec.frame = second;
        }
        else if (first >= 0)
        {
            spec.frame = first;
        }

        // ---- 属性 ----
        const char* attrs = p;
        const std::size_t attrsLen = static_cast<std::size_t>(end - p);

        spec.isBlock = hasEmlFlag(attrs, attrsLen, "block", 5);
        spec.mirror = hasEmlFlag(attrs, attrsLen, "mirror", 6);

        const char* value = nullptr;
        std::size_t valueLen = 0;

        if (findEmlAttr(attrs, attrsLen, "from-y", 6, value, valueLen))
        {
            const char* v = value;
            parseIntValue(v, value + valueLen, spec.fromY);
        }
        if (findEmlAttr(attrs, attrsLen, "height", 6, value, valueLen))
        {
            const char* v = value;
            int h = -1;
            if (parseIntValue(v, value + valueLen, h))
                spec.sliceHeight = h;
        }
        if (findEmlAttr(attrs, attrsLen, "offset-y", 8, value, valueLen))
        {
            const char* v = value;
            if (parseIntValue(v, value + valueLen, spec.offsetY))
                spec.hasOffsetY = true;
        }
        if (findEmlAttr(attrs, attrsLen, "valign", 6, value, valueLen))
        {
            if (valueLen == 3 && equalsIgnoreCaseAscii(value, "top", 3))
                spec.valign = imageVAlign::Top;
            else if (valueLen == 6 && equalsIgnoreCaseAscii(value, "bottom", 6))
                spec.valign = imageVAlign::Bottom;
            else
                spec.valign = imageVAlign::Middle;
        }

        return true;
    }

} // namespace H3FontExtension
