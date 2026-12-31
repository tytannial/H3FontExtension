//===----------------------------------------------------------------------===//
// 纯逻辑测试：GBK 编码判定/转换、RGB565 颜色转换、拆行与颜色码解析
//
// 不依赖游戏进程，可在开发机直接运行；布局核心算法通过注入固定测宽/
// 颜色实现验证（textLayoutCore.h 模板）。
//===----------------------------------------------------------------------===//

#include "H3FontExtension.h"
#include "chatInputCore.h"
#include "config.h"
#include "eraText.h"
#include "glyphRasterizer.h"
#include "pngImage.h"
#include "textLayoutCore.h"

#include <Windows.h>
#include <cwchar>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace H3FontExtension;

namespace
{
    int gChecks = 0;
    int gFailures = 0;

#define CHECK(cond)                                                          \
    do                                                                       \
    {                                                                        \
        ++gChecks;                                                           \
        if (!(cond))                                                         \
        {                                                                    \
            ++gFailures;                                                     \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                    \
    } while (0)

    /** @brief 测试测宽：ASCII 1px，其余（双字节字符）2px */
    struct test_width
    {
        int operator()(wchar_t ch) const
        {
            return (ch >= 0x20 && ch <= 0x7E) ? 1 : 2;
        }
    };

    /** @brief 测试颜色表：red / g，其余回退 */
    struct test_colors
    {
        uint32_t operator()(const char* code, std::size_t len, uint32_t fallback, bool /*is32bit*/) const
        {
            if (len == 3 && std::memcmp(code, "red", 3) == 0)
                return 0x00FF0000;
            if (len == 1 && code[0] == 'g')
                return 0x0000FF00;
            return fallback;
        }
    };

    /** @brief 测试颜色解析：模拟生产 color_resolver 的 ERA 兼容路径 */
    struct test_colors_eml
    {
        uint32_t operator()(const char* code, std::size_t len, uint32_t fallback, bool is32bit) const
        {
            if (len == 0)
                return fallback;

            if (isEmlTextTag(code, len))
            {
                const char* value = nullptr;
                std::size_t valueLen = 0;
                if (!findEmlAttr(code + 4, len - 4, "color", 5, value, valueLen))
                    return fallback;
                code = value;
                len = valueLen;
            }

            // 与生产实现一致：色名/十六进制只取首个 token（属性以空格分隔）
            const std::size_t tokenLen = firstTokenLength(code, len);

            uint32_t rgb = 0;
            if (parseHexColorCode(code, tokenLen, rgb))
                return is32bit ? rgb : static_cast<uint32_t>(rgb888ToRgb565(rgb));

            if (tokenLen == 3 && equalsIgnoreCaseAscii(code, "red", 3))
                return 0x00FF0000;
            return fallback;
        }
    };

    /** @brief 测试 ERA 规范化时的 H3CN 扩展色名查找（red / blue） */
    struct test_era_color_names
    {
        bool operator()(const char* name, std::size_t len, uint32_t& rgb) const
        {
            if (len == 3 && equalsIgnoreCaseAscii(name, "red", 3))
            {
                rgb = 0x00FF0000;
                return true;
            }
            if (len == 4 && equalsIgnoreCaseAscii(name, "blue", 4))
            {
                rgb = 0x000000FF;
                return true;
            }
            return false;
        }
    };

    /** @brief 规范化 ERA EML 文本（测试用颜色表） */
    std::string normalizeEraForTest(const char* text, bool oldClosingBracketOpt = false)
    {
        std::string out;
        normalizeEraMarkup(text, out, test_era_color_names{}, oldClosingBracketOpt);
        return out;
    }

    /**
     * @brief 测试内嵌图片实现：DEF 名 "img" 宽度固定 4px
     *
     * 同时提供两种签名，分别注入 splitTextIntoLines/forEachVisibleChar（度量）
     * 与 preprocessLine（锚点收集）；块级图片固定占 2 行以便断言。
     */
    struct test_images
    {
        bool operator()(const char* code, std::size_t len, imageTokenMetrics& out) const
        {
            inlineImageSpec spec;
            if (!parseInlineImageTag(code, len, spec) || spec.defName != "img")
                return false;

            out.width = 4;
            out.isBlock = spec.isBlock;
            out.numLines = spec.isBlock ? 2 : 1;
            return true;
        }

        bool operator()(const char* code, std::size_t len, imageAnchor& anchor) const
        {
            inlineImageSpec spec;
            if (!parseInlineImageTag(code, len, spec) || spec.defName != "img")
                return false;

            anchor.width = 4;
            anchor.height = 4;
            anchor.group = spec.group;
            anchor.frame = spec.frame;
            anchor.isBlock = spec.isBlock;
            anchor.mirror = spec.mirror;
            anchor.sliceStartY = 0;
            anchor.sliceHeight = 4;
            anchor.numLines = spec.isBlock ? 2 : 1;
            return true;
        }
    };

    void testIsSingleByte()
    {
        CHECK(isSingleByte(0x00));
        CHECK(isSingleByte(0x20));
        CHECK(isSingleByte(0x7E));
        CHECK(isSingleByte(0x80)); // CP936 单字节欧元符号
        CHECK(isSingleByte(0xFF)); // 填充值
        CHECK(!isSingleByte(0x81));
        CHECK(!isSingleByte(0xB0));
        CHECK(!isSingleByte(0xFE));
    }

    void testIsDBCSLeadByte()
    {
        CHECK(isDBCSLeadByte(0x81, 0x40));
        CHECK(isDBCSLeadByte(0xB0, 0xA1));
        CHECK(isDBCSLeadByte(0xFE, 0xFE));
        CHECK(!isDBCSLeadByte(0x80, 0xA1)); // 首字节 < 0x81
        CHECK(!isDBCSLeadByte(0xB0, 0x3F)); // 尾字节 < 0x40
        CHECK(!isDBCSLeadByte(0xB0, 0x7F)); // 0x7F 为非法码位
        CHECK(!isDBCSLeadByte(0xB0, 0xFF)); // 尾字节 > 0xFE
    }

    void testRgb888ToRgb565()
    {
        CHECK(rgb888ToRgb565(0x000000) == 0x0000);
        CHECK(rgb888ToRgb565(0xFF0000) == 0xF800);
        CHECK(rgb888ToRgb565(0x00FF00) == 0x07E0);
        CHECK(rgb888ToRgb565(0x0000FF) == 0x001F);
        CHECK(rgb888ToRgb565(0xFFFFFF) == 0xFFFF);
        CHECK(rgb888ToRgb565(0xF8FC00) == 0xFFE0);
    }

    void testFontColorIndex()
    {
        // 原版 font::GetColor：普通颜色方案从 1 起，调色板偏移 +9
        CHECK(fontColorIndex(font::PRIMARY) == 10);
        CHECK(fontColorIndex(font::WHITE) == 13);
        CHECK(fontColorIndex(font::WHITE_PLAYER) == 19);

        // CUSTOM_COLOR 置位时低 8 位即调色板索引（不能清掉低位 0x01）
        CHECK(fontColorIndex(font::CUSTOM_COLOR) == 0);
        CHECK(fontColorIndex(font::CUSTOM_COLOR | 1) == 1);
        CHECK(fontColorIndex(font::CUSTOM_COLOR | 5) == 5);
        CHECK(fontColorIndex(font::CUSTOM_COLOR | 255) == 255);
    }

    void testEraColorParsing()
    {
        eraTextColor color;

        // ERA 短色名：g 为金色、r 为暗红（与 H3CN.toml 的 SoD_SP 配色不同）
        parseEraColorToken("g", 1, test_era_color_names{}, color);
        CHECK(!color.isDefault && color.rgb == 0xFFE794 && color.alpha == 255);
        parseEraColorToken("r", 1, test_era_color_names{}, color);
        CHECK(!color.isDefault && color.rgb == 0xF2223E);
        parseEraColorToken("a", 1, test_era_color_names{}, color);
        CHECK(!color.isDefault && color.rgb == 0x00FFFF);

        // 6 位十六进制：不透明 RGB
        parseEraColorToken("FF0000", 6, test_era_color_names{}, color);
        CHECK(!color.isDefault && color.rgb == 0xFF0000 && color.alpha == 255);

        // 8 位十六进制：RRGGBBAA
        parseEraColorToken("FF000080", 8, test_era_color_names{}, color);
        CHECK(!color.isDefault && color.rgb == 0xFF0000 && color.alpha == 0x80);

        // 少于 7 位的十六进制按数值处理（ERA TryStrToInt('$...') 语义）
        parseEraColorToken("F00", 3, test_era_color_names{}, color);
        CHECK(!color.isDefault && color.rgb == 0x000F00 && color.alpha == 255);

        // 旧 H3CN 的 # 前缀写法仍兼容
        parseEraColorToken("#00FF00", 7, test_era_color_names{}, color);
        CHECK(!color.isDefault && color.rgb == 0x00FF00);

        // 名称回退查找
        parseEraColorToken("red", 3, test_era_color_names{}, color);
        CHECK(!color.isDefault && color.rgb == 0xFF0000);

        // 未知颜色回退默认色
        parseEraColorToken("notacolor", 9, test_era_color_names{}, color);
        CHECK(color.isDefault);

        // ERA NameColor API 动态注册颜色（大小写不敏感）
        registerEraDynamicColor("MyColor", 0x80112233u);
        parseEraColorToken("MYCOLOR", 7, test_era_color_names{}, color);
        CHECK(!color.isDefault && color.rgb == 0x112233 && color.alpha == 0x80);
    }

    void testEraMarkupNormalize()
    {
        // 颜色标签规范化为显式 8 位状态标签
        CHECK(normalizeEraForTest("a{~red}b") == "}a{~FF0000FF}b");

        // 原生 {}：ERA 语义为金色高亮，} 出栈恢复
        CHECK(normalizeEraForTest("a{x}b") == "}a{~FFE794FF}x}b");

        // {~} 关闭最近的颜色块
        CHECK(normalizeEraForTest("a{~red}b{~}c") == "}a{~FF0000FF}b}c");

        // 嵌套：关闭 blue 后恢复 red
        CHECK(normalizeEraForTest("a{~red}{~blue}b{~}c") ==
            "}a{~FF0000FF}{~0000FFFF}b{~FF0000FF}c");

        // {~text} 无 color 属性时保持当前颜色，只更新对齐
        CHECK(normalizeEraForTest("a{~red}{~text align=center}b") ==
            "}a{~FF0000FF}{~FF0000FF align=center}b");

        // 显式换行后补发状态（新行首的标签）
        CHECK(normalizeEraForTest("a{~red}b\nc") == "}a{~FF0000FF}b\n{~FF0000FF}c");

        // 对齐单独的块：默认颜色 + align
        CHECK(normalizeEraForTest("a{~text align=center}b") ==
            "}a{~text align=center}b");

        // OldClosingBracketOpt：单个 } 清空全部打开标签
        CHECK(normalizeEraForTest("a{~red}{~blue}b}", true) ==
            "}a{~FF0000FF}{~0000FFFF}b}");

        // GBK 尾字节恰为 '{' / '}' 的字符必须按双字节字符处理
        CHECK(normalizeEraForTest("A\x81\x7B" "B{~red}x") ==
            "}A\x81\x7B" "B{~FF0000FF}x");
    }

    void testEncodingTables()
    {
        // 默认 GBK（CP936）：可表示性判定与双字节往返
        CHECK(extFont::IsEncodableChar(L'A'));
        CHECK(extFont::IsEncodableChar(L'中'));
        CHECK(!extFont::IsEncodableChar(L'\uD55C')); // 韩文音节不在 GBK
        CHECK(extFont::SingleByteToWchar('A') == L'A');
        CHECK(extFont::SingleByteToWchar(0x80) == L'\u20AC'); // GBK 单字节欧元符号

        // GBK 编码往返：L'中' → WideCharToMultiByte 反查字节 → DBCSToWchar 还原
        char gbk[2] = {};
        const wchar_t wch = L'中';
        const int len = ::WideCharToMultiByte(936, 0, &wch, 1, gbk, 2, nullptr, nullptr);
        CHECK(len == 2);
        if (len == 2)
        {
            const wchar_t back = extFont::DBCSToWchar(
                static_cast<uint8_t>(gbk[0]), static_cast<uint8_t>(gbk[1]));
            CHECK(back == wch);
        }
    }

    /** @brief 双字节字符在指定代码页下的编解码往返验证 */
    bool checkCodePageRoundTrip(uint32_t codePage, wchar_t ch)
    {
        char bytes[4] = {};
        const int len = ::WideCharToMultiByte(codePage, 0, &ch, 1, bytes, 4, nullptr, nullptr);
        if (len != 2)
            return false;
        return extFont::DBCSToWchar(
            static_cast<uint8_t>(bytes[0]), static_cast<uint8_t>(bytes[1])) == ch;
    }

    void testLegacyEncodings()
    {
        // 繁体中文 BIG5（CP950）
        extFont::InitEncodingTables(950);
        CHECK(extFont::IsEncodableChar(L'中'));
        CHECK(checkCodePageRoundTrip(950, L'中'));
        CHECK(isDBCSLeadByte(0xA4, 0xA4));
        CHECK(isSingleByte(0x80)); // BIG5 首字节下限 0xA1 附近，0x80 为单字节

        // 韩语 EUC-KR（CP949）
        extFont::InitEncodingTables(949);
        CHECK(extFont::IsEncodableChar(L'가'));
        CHECK(checkCodePageRoundTrip(949, L'가'));
        CHECK(isDBCSLeadByte(0xB0, 0xA1));

        // 日语 Shift-JIS（CP932）
        extFont::InitEncodingTables(932);
        CHECK(extFont::IsEncodableChar(L'あ'));
        CHECK(checkCodePageRoundTrip(932, L'あ'));
        CHECK(extFont::IsEncodableChar(L'\uFF71')); // 半角片假名 ｱ（单字节 0xB1）
        CHECK(extFont::SingleByteToWchar(0xB1) == L'\uFF71');
        CHECK(!isDBCSLeadByte(0x82, 0x3F));         // Shift-JIS 尾字节下限 0x40

        // 代码页 0：使用系统 ANSI 代码页（GetACP）
        extFont::InitEncodingTables(0);
        CHECK(gCodePage == ::GetACP());

        // 无效代码页：同样回退系统 ANSI 代码页（GetACP）
        extFont::InitEncodingTables(99999);
        CHECK(gCodePage == ::GetACP());

        // 恢复默认 GBK，避免影响后续用例
        extFont::InitEncodingTables(936);
    }

    /** @brief 按代码页把宽字符串转成多字节（测试辅助） */
    std::string encodeWide(uint32_t codePage, const wchar_t* text)
    {
        const int length = static_cast<int>(std::wcslen(text));
        if (length == 0)
            return {};
        const int bytes = ::WideCharToMultiByte(codePage, 0, text, length, nullptr, 0, nullptr, nullptr);
        if (bytes <= 0)
            return {};
        std::string result(static_cast<std::size_t>(bytes), '\0');
        ::WideCharToMultiByte(codePage, 0, text, length, result.data(), bytes, nullptr, nullptr);
        return result;
    }

    void testChatDbcsBoundaries()
    {
        extFont::InitEncodingTables(936);

        // A(1) + 中(D6 D0) + B(1)
        const std::string text = "A" "\xD6\xD0" "B";
        CHECK(text.size() == 4);
        CHECK(chatInput::charLengthAt(text, 0) == 1);
        CHECK(chatInput::charLengthAt(text, 1) == 2);
        CHECK(chatInput::charLengthAt(text, 3) == 1);

        CHECK(chatInput::normalizeCursor(text, 0) == 0);
        CHECK(chatInput::normalizeCursor(text, 1) == 1);
        CHECK(chatInput::normalizeCursor(text, 2) == 1); // 字符中间归到起始位置
        CHECK(chatInput::normalizeCursor(text, 3) == 3);
        CHECK(chatInput::normalizeCursor(text, 4) == 4);
        CHECK(chatInput::normalizeCursor(text, 99) == 4);

        CHECK(chatInput::previousBoundary(text, 0) == 0);
        CHECK(chatInput::previousBoundary(text, 1) == 0);
        CHECK(chatInput::previousBoundary(text, 2) == 0); // 中间位置归一到“中”，再取其前一字符 A
        CHECK(chatInput::previousBoundary(text, 3) == 1); // 中 之前是 A
        CHECK(chatInput::previousBoundary(text, 4) == 3); // B 之前是中

        CHECK(chatInput::nextBoundary(text, 0) == 1);
        CHECK(chatInput::nextBoundary(text, 1) == 3);
        CHECK(chatInput::nextBoundary(text, 2) == 3); // 中间位置跳到字符之后
        CHECK(chatInput::nextBoundary(text, 3) == 4);
        CHECK(chatInput::nextBoundary(text, 4) == 4);
    }

    void testChatCommitConversion()
    {
        // 控制字符、原版颜色标签字符、非 BMP 字符（代理对）均不能进入聊天缓冲
        const wchar_t input[] = L"你好，H3!{x}\t\n世界" L"\xD83D\xDE00";
        const std::string converted = chatInput::convertCommitText(
            input, std::wcslen(input), 936);
        const std::string expected = encodeWide(936, L"你好，H3!x世界");
        CHECK(converted == expected);
        CHECK(converted.find('{') == std::string::npos);
        CHECK(converted.find('}') == std::string::npos);
        CHECK(converted.find('\n') == std::string::npos);
        CHECK(converted.size() == expected.size());

        // 非法代理项、空指针与空串安全
        const wchar_t loneSurrogate[] = { 0xD83D, L'A' };
        CHECK(chatInput::convertCommitText(loneSurrogate, 2, 936) == "A");
        CHECK(chatInput::convertCommitText(nullptr, 10, 936).empty());
        CHECK(chatInput::convertCommitText(L"", 0, 936).empty());

        // 当前代码页无法表示的字符跳过，不产生 '?' 或 best-fit 替换
        extFont::InitEncodingTables(950); // Big5
        const std::string big5 = chatInput::convertCommitText(L"あ中", 2, 950);
        CHECK(big5 == encodeWide(950, L"中"));

        extFont::InitEncodingTables(1252);
        const std::string latin = chatInput::convertCommitText(L"中A", 2, 1252);
        CHECK(latin == "A");

        extFont::InitEncodingTables(936);
    }

    void testChatEditKeys()
    {
        extFont::InitEncodingTables(936);
        const std::string text = "A" "\xD6\xD0" "B"; // A + 中 + B，长度 4

        // 左/右在双字节字符两侧整字跳跃
        auto edit = chatInput::evaluateEditKey(text, 3, 0x4B); // Left，光标在“中”后
        CHECK(edit.handled && !edit.erase && edit.cursor == 1);
        edit = chatInput::evaluateEditKey(text, 1, 0x4D);      // Right，光标在“中”前
        CHECK(edit.handled && !edit.erase && edit.cursor == 3);

        // 退格/Delete 整字删除（0x0E、0x7F 两种退格编码都覆盖）
        edit = chatInput::evaluateEditKey(text, 3, 0x0E);
        CHECK(edit.handled && edit.erase && edit.eraseStart == 1 && edit.eraseCount == 2
            && edit.cursor == 1);
        edit = chatInput::evaluateEditKey(text, 3, 0x7F);
        CHECK(edit.handled && edit.erase && edit.eraseStart == 1 && edit.eraseCount == 2);
        edit = chatInput::evaluateEditKey(text, 1, 0x53); // Delete，光标在“中”前
        CHECK(edit.handled && edit.erase && edit.eraseStart == 1 && edit.eraseCount == 2
            && edit.cursor == 1);

        // 单字节字符周围保持原版按字节处理
        CHECK(!chatInput::evaluateEditKey(text, 0, 0x4B).handled); // 行首 Left
        CHECK(!chatInput::evaluateEditKey(text, 4, 0x4D).handled); // 行尾 Right
        CHECK(!chatInput::evaluateEditKey(text, 3, 0x4D).handled); // B 前 Right（单字节）
        CHECK(!chatInput::evaluateEditKey(text, 3, 0x53).handled); // B 前 Delete（单字节）
        CHECK(!chatInput::evaluateEditKey(text, 1, 0x0E).handled); // A 后 Backspace（单字节）

        // 光标异常落在“中”的尾字节上：先归一，不拆字
        edit = chatInput::evaluateEditKey(text, 2, 0x4B); // Left → 字符起点
        CHECK(edit.handled && !edit.erase && edit.cursor == 1);
        edit = chatInput::evaluateEditKey(text, 2, 0x4D); // Right → 越过“中”
        CHECK(edit.handled && !edit.erase && edit.cursor == 3);
        edit = chatInput::evaluateEditKey(text, 2, 0x0E); // Backspace → 只归一
        CHECK(edit.handled && !edit.erase && edit.cursor == 1);
        edit = chatInput::evaluateEditKey(text, 2, 0x53); // Delete → 只归一
        CHECK(edit.handled && !edit.erase && edit.cursor == 1);

        // 纯 ASCII：全部交还原版
        for (int key : { 0x4B, 0x4D, 0x0E, 0x7F, 0x53 })
            CHECK(!chatInput::evaluateEditKey("abc", 1, key).handled);
    }

    void testChatInsertText()
    {
        extFont::InitEncodingTables(936);
        const std::string chinese = encodeWide(936, L"中文");
        CHECK(chinese.size() == 4);

        // 中间插入：光标始终落在整字边界上
        std::string text = "AB";
        std::size_t cursor = 1;
        CHECK(chatInput::insertText(text, cursor, chinese, 100, {}));
        CHECK(text == std::string("A") + chinese + "B");
        CHECK(cursor == 5);

        // 光标位于双字节字符中间：先归到字符起点，不拆字
        text = "A" "\xD6\xD0" "B";
        cursor = 2;
        CHECK(chatInput::insertText(text, cursor, "x", 100, {}));
        CHECK(text == "Ax" "\xD6\xD0" "B");
        CHECK(cursor == 2);

        // 缓冲区余量不足：只接受完整的“中”，拒绝半个双字节字符
        text = "AB";
        cursor = 1;
        CHECK(chatInput::insertText(text, cursor, chinese, 5, {})); // 最大长度5，仅可放2字节
        CHECK(text == std::string("A") + encodeWide(936, L"中") + "B");
        CHECK(cursor == 3);

        // 再放不下一个完整字符时返回 false 且原文不变
        text = "A" "\xD6\xD0" "B";
        cursor = 3;
        CHECK(!chatInput::insertText(text, cursor, chinese, 4, {}));
        CHECK(text == "A" "\xD6\xD0" "B");
        CHECK(cursor == 3);

        // 像素/行宽约束（由调用方以 fits 回调提供）：整字回退
        text = "AB";
        cursor = 1;
        const auto maxLen = [](const std::string& candidate) { return candidate.size() <= 4; };
        CHECK(chatInput::insertText(text, cursor, chinese, 100, maxLen));
        CHECK(text == std::string("A") + encodeWide(936, L"中") + "B");
        CHECK(cursor == 3);

        text = "AB";
        cursor = 1;
        const auto tooLong = [](const std::string& candidate) { return candidate.size() <= 3; };
        CHECK(!chatInput::insertText(text, cursor, chinese, 100, tooLong));
        CHECK(text == "AB");
        CHECK(cursor == 1);

        // 仅有一字节余量：必须拒绝整个双字节字符
        text = "A";
        cursor = 1;
        CHECK(!chatInput::insertText(text, cursor, chinese, 2, {}));
        CHECK(text == "A");
    }

    void testSplitWords()
    {
        // "ab cd"：box=4 → "ab" 与 "cd" 分两行（空格不落行首）
        std::vector<textLineStruct> lines;
        splitTextIntoLines(test_width{}, test_images{}, true, "ab cd", 4, lines);
        CHECK(lines.size() == 2);
        if (lines.size() == 2)
        {
            CHECK(lines[0].text == "ab" && lines[0].line_width == 2);
            CHECK(lines[1].text == "cd" && lines[1].line_width == 2);
        }
    }

    void testSplitCJK()
    {
        // 三个汉字（各 2px），box=4 → 每行两个 / 一个，超宽词逐字符拆行
        const char text[] = "\xD6\xD0\xCE\xC4\xD7\xD6"; // 中文字（GBK）
        std::vector<textLineStruct> lines;
        splitTextIntoLines(test_width{}, test_images{}, true, text, 4, lines);
        CHECK(lines.size() == 2);
        if (lines.size() == 2)
        {
            CHECK(lines[0].text.size() == 4 && lines[0].line_width == 4);
            CHECK(lines[1].text.size() == 2 && lines[1].line_width == 2);
        }
    }

    void testSplitLongCJKWordFill()
    {
        // 英文词 + 空格 + 超长中文串（超宽词）：第一行继续填满，而非 "ERA" 独占一行
        const char text[] = "ERA 3\xD6\xD0\xCE\xC4\xB2\xE2\xCA\xD4\xCE\xC4\xB1\xBE"; // "ERA 3中文测试文本"
        std::vector<textLineStruct> lines;
        splitTextIntoLines(test_width{}, test_images{}, true, text, 8, lines);
        CHECK(lines.size() == 3);
        if (lines.size() == 3)
        {
            CHECK(lines[0].text == "ERA 3\xD6\xD0"); // "ERA 3中"
            CHECK(lines[0].line_width == 7);
            CHECK(lines[2].text == "\xB1\xBE"); // "本"
        }
    }

    void testSplitExplicitNewline()
    {
        std::vector<textLineStruct> lines;
        splitTextIntoLines(test_width{}, test_images{}, true, "a\nb", 10, lines);
        CHECK(lines.size() == 2);
        if (lines.size() == 2)
        {
            CHECK(lines[0].text == "a");
            CHECK(lines[1].text == "b");
        }
    }

    void testWrappedLineMetrics()
    {
        // 按词折行：`a b c d` 在 3px 下是 `a b` / `c d`，不是逐字符折行的 3 行
        wrappedLineMetrics metrics = measureWrappedLines(test_width{}, test_images{}, true, "a b c d", 3);
        CHECK(metrics.count == 2);
        CHECK(metrics.maxWidth == 3);

        // 最大行宽必须与实际拆行一致（`a bb` 4px，而不是贪心起点含空格的 6px）
        metrics = measureWrappedLines(test_width{}, test_images{}, true, "a bb cc", 6);
        CHECK(metrics.count == 2);
        CHECK(metrics.maxWidth == 4);

        // 块级图片的占位行计入行数
        metrics = measureWrappedLines(test_width{}, test_images{}, true, "abc {~>img block} def", 30);
        CHECK(metrics.count == 4);
        CHECK(metrics.maxWidth == 4);

        // 显式换行
        metrics = measureWrappedLines(test_width{}, test_images{}, true, "a\nb", 10);
        CHECK(metrics.count == 2);
        CHECK(metrics.maxWidth == 1);

        // 空文本
        metrics = measureWrappedLines(test_width{}, test_images{}, true, "", 10);
        CHECK(metrics.count == 0);
        CHECK(metrics.maxWidth == 0);

        // 中文超宽词按字符填充当前行，与 splitTextIntoLines 一致
        metrics = measureWrappedLines(test_width{}, test_images{}, true, "\xD6\xD0\xCE\xC4\xB2\xE2\xCA\xD4", 4);
        CHECK(metrics.count == 2);
        CHECK(metrics.maxWidth == 4);
    }

    void testEraNormalizedLayout()
    {
        // 颜色状态跨显式换行保持
        std::string text = normalizeEraForTest("a{~red}b\nc");
        std::vector<textLineStruct> lines;
        splitTextIntoLines(test_width{}, test_images{}, true, text.c_str(), 10, lines);
        CHECK(lines.size() == 2);
        if (lines.size() == 2)
        {
            cleanLine first;
            preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, lines[0],
                0x00111111, 0x00222222, true, first);
            cleanLine second;
            preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, lines[1],
                0x00111111, 0x00222222, true, second);

            CHECK(first.text == "ab");
            CHECK(!first.stops.empty() && first.stops[0].color == 0x00FF0000);
            CHECK(second.text == "c");
            CHECK(!second.stops.empty() && second.stops[0].color == 0x00FF0000);
        }

        // ERA 原生 {} 高亮为金色
        text = normalizeEraForTest("a{x}b");
        lines.clear();
        splitTextIntoLines(test_width{}, test_images{}, true, text.c_str(), 10, lines);
        CHECK(lines.size() == 1);
        if (lines.size() == 1)
        {
            cleanLine clean;
            preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, lines[0],
                0x00111111, 0x00222222, true, clean);
            CHECK(clean.text == "axb");
            CHECK(!clean.stops.empty() && clean.stops[0].byte_pos == 1);
            CHECK(!clean.stops.empty() && clean.stops[0].color == 0x00FFE794);
        }

        // 块级图片行继承对齐标签；图片后恢复颜色状态
        text = normalizeEraForTest("{~text align=center}{~>img block}abc");
        lines.clear();
        splitTextIntoLines(test_width{}, test_images{}, true, text.c_str(), 30, lines);
        CHECK(lines.size() == 3);
        if (lines.size() == 3)
        {
            cleanLine imageLine;
            preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, lines[0],
                0x00111111, 0x00222222, true, imageLine);
            CHECK(imageLine.align == font::CENTER_JUSTIFIED);
            CHECK(imageLine.images.size() == 1);

            cleanLine textLine;
            preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, lines[2],
                0x00111111, 0x00222222, true, textLine);
            CHECK(textLine.align == font::CENTER_JUSTIFIED);
            CHECK(textLine.text == "abc");
        }

        // 块级图片后的换行不应额外生成空行
        text = normalizeEraForTest("{~>img block}\nb");
        lines.clear();
        splitTextIntoLines(test_width{}, test_images{}, true, text.c_str(), 30, lines);
        CHECK(lines.size() == 3);
        if (lines.size() == 3)
        {
            CHECK(lines[0].line_width == 4);
            CHECK(lines[1].line_width == 0);
            cleanLine textLine;
            preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, lines[2],
                0x00111111, 0x00222222, true, textLine);
            CHECK(textLine.text == "b");
        }

        // 颜色状态跨块级图片保持
        text = normalizeEraForTest("{~red}{~>img block}abc");
        lines.clear();
        splitTextIntoLines(test_width{}, test_images{}, true, text.c_str(), 30, lines);
        CHECK(lines.size() == 3);
        if (lines.size() == 3)
        {
            cleanLine textLine;
            preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, lines[2],
                0x00111111, 0x00222222, true, textLine);
            CHECK(textLine.text == "abc");
            CHECK(!textLine.stops.empty() && textLine.stops[0].color == 0x00FF0000);
        }

        // 标签后紧跟空格：标签不能因宽度为 0 被丢弃，后续文本仍须着色
        text = normalizeEraForTest("{~red} abc");
        lines.clear();
        splitTextIntoLines(test_width{}, test_images{}, true, text.c_str(), 10, lines);
        CHECK(lines.size() == 1);
        if (lines.size() == 1)
        {
            cleanLine textLine;
            preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, lines[0],
                0x00111111, 0x00222222, true, textLine);
            CHECK(textLine.text == " abc"); // ERA 保留标签后的行首空格
            CHECK(!textLine.stops.empty() && textLine.stops[0].color == 0x00FF0000);
        }

        // 对齐标签后紧跟空格同样保持对齐
        text = normalizeEraForTest("{~text align=center} abc");
        lines.clear();
        splitTextIntoLines(test_width{}, test_images{}, true, text.c_str(), 10, lines);
        CHECK(lines.size() == 1);
        if (lines.size() == 1)
        {
            cleanLine textLine;
            preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, lines[0],
                0x00111111, 0x00222222, true, textLine);
            CHECK(textLine.text == " abc");
            CHECK(textLine.align == font::CENTER_JUSTIFIED);
        }

        // 显式换行后的行首空格：ERA 保留，且测量行数与拆分结果一致
        text = normalizeEraForTest("a\n  b");
        lines.clear();
        splitTextIntoLines(test_width{}, test_images{}, true, text.c_str(), 10, lines);
        CHECK(lines.size() == 2);
        if (lines.size() == 2)
        {
            cleanLine textLine;
            preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, lines[1],
                0x00111111, 0x00222222, true, textLine);
            CHECK(textLine.text == "  b");
            CHECK(lines[1].line_width == 3);
        }
        CHECK(measureWrappedLines(test_width{}, test_images{}, true, text.c_str(), 10).count == 2);
    }

    void testEmlTextTagKeepsColor()
    {
        textLineStruct src;
        src.text = "{~red}{~text align=center}x";
        src.line_width = 1;

        cleanLine clean;
        preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, src,
            0x00111111, 0x00222222, true, clean);
        CHECK(clean.text == "x");
        CHECK(clean.align == font::CENTER_JUSTIFIED);
        CHECK(!clean.stops.empty() && clean.stops[0].color == 0x00FF0000);

        // RRGGBBAA 的透明度进入 colorStop（供绘制阶段混合）
        textLineStruct alphaSrc;
        alphaSrc.text = "{~FF000080}x";
        alphaSrc.line_width = 1;
        cleanLine alphaClean;
        preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, alphaSrc,
            0x00111111, 0x00222222, true, alphaClean);
        CHECK(alphaClean.text == "x");
        CHECK(!alphaClean.stops.empty() && alphaClean.stops[0].alpha == 0x80);
    }

    void testPngAlphaCrop()
    {
        // 6x5 RGBA：透明边，非透明区域 x=1..4 / y=1..4（其中 (4,4) alpha=1）
        static const uint8_t png[] = {
            0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D,
            0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x05,
            0x08, 0x06, 0x00, 0x00, 0x00, 0x66, 0x58, 0x9D, 0xE6, 0x00, 0x00, 0x00,
            0x1F, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x60, 0xC0, 0x01, 0x18,
            0x41, 0xC4, 0x7F, 0x30, 0x82, 0x0B, 0x80, 0xC5, 0x98, 0x70, 0xE9, 0xC0,
            0x29, 0x81, 0x09, 0xFE, 0x43, 0x8C, 0x02, 0x00, 0xC3, 0xC1, 0x03, 0x06,
            0x7F, 0xE5, 0x82, 0xEA, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44,
            0xAE, 0x42, 0x60, 0x82
        };

        wchar_t tempDir[MAX_PATH] = {};
        wchar_t path[MAX_PATH] = {};
        if (::GetTempPathW(MAX_PATH, tempDir) == 0
            || ::GetTempFileNameW(tempDir, L"png", 0, path) == 0)
        {
            return;
        }

        const HANDLE file = ::CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return;
        DWORD written = 0;
        const BOOL writeOk = ::WriteFile(file, png, static_cast<DWORD>(sizeof(png)), &written, nullptr);
        ::CloseHandle(file);

        if (writeOk)
        {
            int x = 0, y = 0, w = 0, h = 0;
            if (computePngAlphaCrop(path, 6, 5, x, y, w, h))
            {
                CHECK(x == 1 && y == 1 && w == 4 && h == 4);
            }
            // 无法动态加载 WIC 的环境（如 XP）允许回退，不算失败
        }
        ::DeleteFileW(path);
    }

    void testSplitColorCodeWidth()
    {
        // 颜色码不参与宽度："{~red}ab" 宽 2，且原始标记保留在行缓冲中
        std::vector<textLineStruct> lines;
        splitTextIntoLines(test_width{}, test_images{}, true, "{~red}ab", 10, lines);
        CHECK(lines.size() == 1);
        if (lines.size() == 1)
        {
            CHECK(lines[0].line_width == 2);
            CHECK(lines[0].text == "{~red}ab");
        }
    }

    void testPreprocessColors()
    {
        textLineStruct src;
        src.text = "a{~red}b}c";
        src.line_width = 3;

        cleanLine clean;
        preprocessLine(test_width{}, test_colors{}, test_images{}, true, src, 0x00111111, 0x00222222, true, clean);

        CHECK(clean.text == "abc");
        CHECK(clean.line_width == 3);
        CHECK(clean.advances.size() == 3);
        CHECK(clean.stops.size() == 2);
        if (clean.stops.size() == 2)
        {
            CHECK(clean.stops[0].byte_pos == 1 && clean.stops[0].color == 0x00FF0000);
            CHECK(clean.stops[1].byte_pos == 2 && clean.stops[1].color == 0x00111111);
        }
    }

    void testColorDisabled()
    {
        // 颜色功能关闭：{~red} 等同高亮 {，使用高亮色
        textLineStruct src;
        src.text = "{~red}a";
        src.line_width = 1;

        cleanLine clean;
        preprocessLine(test_width{}, test_colors{}, test_images{}, false, src, 0x00111111, 0x00222222, true, clean);

        CHECK(clean.text == "a");
        CHECK(clean.stops.size() == 1);
        if (clean.stops.size() == 1)
        {
            CHECK(clean.stops[0].byte_pos == 0);
            CHECK(clean.stops[0].color == 0x00222222);
        }
    }

    void testUpdateColorState()
    {
        std::string tag;
        bool highlight = false;
        int align = -1;

        const char seg1[] = "{~red}";
        updateColorState(true, seg1, seg1 + 6, tag, highlight, align);
        CHECK(tag == "{~red}");
        CHECK(!highlight);
        CHECK(align == -1);

        const char seg2[] = "}";
        updateColorState(true, seg2, seg2 + 1, tag, highlight, align);
        CHECK(tag.empty());
        CHECK(!highlight);

        const char seg3[] = "{";
        updateColorState(true, seg3, seg3 + 1, tag, highlight, align);
        CHECK(tag.empty());
        CHECK(highlight);

        // 颜色关闭：{~red} 视为高亮
        tag = "stale";
        highlight = false;
        const char seg4[] = "{~red}";
        updateColorState(false, seg4, seg4 + 6, tag, highlight, align);
        CHECK(tag.empty());
        CHECK(highlight);

        // align 属性独立于颜色开关
        const char seg5[] = "{~text color=Red align=center}";
        updateColorState(false, seg5, seg5 + sizeof(seg5) - 1, tag, highlight, align);
        CHECK(align == font::CENTER_JUSTIFIED);

        // '}' 恢复默认对齐
        const char seg6[] = "}";
        updateColorState(true, seg6, seg6 + 1, tag, highlight, align);
        CHECK(align == -1);
    }

    void testEmlAlign()
    {
        // ERA 语义：颜色标签也可携带 align 属性
        CHECK(parseEmlAlign("text color=Red align=center", 27) == font::CENTER_JUSTIFIED);
        CHECK(parseEmlAlign("red align=right", 15) == font::RIGHT_JUSTIFIED);
        CHECK(parseEmlAlign("red", 3) == -1);

        // 行首对齐标签：写入 cleanLine.align 并从纯净文本中剥离
        textLineStruct src;
        src.text = "{~text align=center}ab";
        src.line_width = 2;

        cleanLine clean;
        preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, src, 0x00111111, 0x00222222, true, clean);
        CHECK(clean.text == "ab");
        CHECK(clean.align == font::CENTER_JUSTIFIED);

        // 色名 + align 属性：颜色与对齐同时解析
        textLineStruct src2;
        src2.text = "{~red align=right}ab";
        src2.line_width = 2;

        cleanLine clean2;
        preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, src2, 0x00111111, 0x00222222, true, clean2);
        CHECK(clean2.text == "ab");
        CHECK(clean2.align == font::RIGHT_JUSTIFIED);
        CHECK(clean2.stops.size() == 1);
        if (clean2.stops.size() == 1)
            CHECK(clean2.stops[0].color == 0x00FF0000);

        // 行中间的对齐标签不影响本行（ERA 行首块语义）
        textLineStruct src3;
        src3.text = "ab{~text align=right}cd";
        src3.line_width = 4;

        cleanLine clean3;
        preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, src3, 0x00111111, 0x00222222, true, clean3);
        CHECK(clean3.text == "abcd");
        CHECK(clean3.align == -1);
    }

    void testAlignInherit()
    {
        // 自动折行时行对齐状态继承到下一行（以标签形式注入、不占宽度）
        std::vector<textLineStruct> lines;
        splitTextIntoLines(test_width{}, test_images{}, true, "{~text align=center}aaaa bbbb", 6, lines);
        CHECK(lines.size() == 2);
        if (lines.size() == 2)
        {
            CHECK(lines[0].text == "{~text align=center}aaaa");
            CHECK(lines[1].text == "{~text align=center}bbbb");
        }
    }

    void testParseHexColorCode()
    {
        uint32_t rgb = 0;
        CHECK(parseHexColorCode("#FF8000", 7, rgb) && rgb == 0xFF8000);
        CHECK(parseHexColorCode("FF8000", 6, rgb) && rgb == 0xFF8000);
        CHECK(parseHexColorCode("ff8000", 6, rgb) && rgb == 0xFF8000);
        // 8 位 RRGGBBAA：忽略 alpha，仅取 RGB
        CHECK(parseHexColorCode("FF800080", 8, rgb) && rgb == 0xFF8000);
        CHECK(parseHexColorCode("#FF800080", 9, rgb) && rgb == 0xFF8000);
        // 非法输入
        CHECK(!parseHexColorCode("FF800", 5, rgb));
        CHECK(!parseHexColorCode("FF80000", 7, rgb));
        CHECK(!parseHexColorCode("GG8000", 6, rgb));
        CHECK(!parseHexColorCode("", 0, rgb));
        CHECK(!parseHexColorCode("#", 1, rgb));
    }

    void testFindEmlAttr()
    {
        const char attrs[] = "color=Red align=\"center\" from-y=10";
        constexpr std::size_t attrsLen = sizeof(attrs) - 1;

        const char* value = nullptr;
        std::size_t valueLen = 0;

        CHECK(findEmlAttr(attrs, attrsLen, "color", 5, value, valueLen));
        CHECK(valueLen == 3 && std::memcmp(value, "Red", 3) == 0);

        CHECK(findEmlAttr(attrs, attrsLen, "align", 5, value, valueLen));
        CHECK(valueLen == 6 && std::memcmp(value, "center", 6) == 0);

        CHECK(findEmlAttr(attrs, attrsLen, "from-y", 6, value, valueLen));
        CHECK(valueLen == 2 && std::memcmp(value, "10", 2) == 0);

        // 键名大小写不敏感
        CHECK(findEmlAttr(attrs, attrsLen, "COLOR", 5, value, valueLen));

        CHECK(!findEmlAttr(attrs, attrsLen, "missing", 7, value, valueLen));
    }

    void testEmlTagSkipping()
    {
        // EML 复合标签含空格，必须整体跳过（不能把属性文本当作可见字符）
        std::vector<textLineStruct> lines;
        splitTextIntoLines(test_width{}, test_images{}, true, "{~text color=Red}ab", 10, lines);
        CHECK(lines.size() == 1);
        if (lines.size() == 1)
        {
            CHECK(lines[0].line_width == 2);
            CHECK(lines[0].text == "{~text color=Red}ab");
        }

        // 未匹配到资源的图片标签按零宽跳过（test_images 仅识别 "img"）
        lines.clear();
        splitTextIntoLines(test_width{}, test_images{}, true, "{~>image:1:2 block}ab", 10, lines);
        CHECK(lines.size() == 1);
        if (lines.size() == 1)
        {
            CHECK(lines[0].line_width == 2);
        }
    }

    void testPreprocessEml()
    {
        textLineStruct src;
        src.text = "{~text color=#00FF00}x";
        src.line_width = 1;

        cleanLine clean;
        preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, src, 0x00111111, 0x00222222, true, clean);

        CHECK(clean.text == "x");
        CHECK(clean.stops.size() == 1);
        if (clean.stops.size() == 1)
        {
            CHECK(clean.stops[0].byte_pos == 0);
            CHECK(clean.stops[0].color == 0x0000FF00);
        }

        // 无 # 的 6 位十六进制与 8 位 RRGGBBAA（32 位与 16 位两条路径）
        CHECK(test_colors_eml{}(("FF0000"), 6, 0xBAD, true) == 0x00FF0000);
        CHECK(test_colors_eml{}(("FF000080"), 8, 0xBAD, true) == 0x00FF0000);
        CHECK(test_colors_eml{}(("FF0000"), 6, 0xBAD, false) == rgb888ToRgb565(0xFF0000));

        // 大小写不敏感命名颜色
        CHECK(test_colors_eml{}(("RED"), 3, 0xBAD, true) == 0x00FF0000);

        // EML 标签无 color 属性 → 回退
        const char noColor[] = "text align=center";
        CHECK(test_colors_eml{}(noColor, sizeof(noColor) - 1, 0xBAD, true) == 0xBAD);
    }

    void testParseInlineImageTag()
    {
        inlineImageSpec spec;

        // 基本：仅 DEF 名
        CHECK(parseInlineImageTag(">img", 4, spec));
        CHECK(spec.defName == "img" && spec.group == 0 && spec.frame == 0);
        CHECK(!spec.isBlock && !spec.mirror);
        CHECK(spec.valign == imageVAlign::Middle);

        // 单参数 = frame
        CHECK(parseInlineImageTag(">img:3", 6, spec));
        CHECK(spec.group == 0 && spec.frame == 3);

        // 双参数 = group:frame
        CHECK(parseInlineImageTag(">img:2:5", 8, spec));
        CHECK(spec.group == 2 && spec.frame == 5);

        // 引号包裹的 DEF 名（可含空格）
        CHECK(parseInlineImageTag(">\"my def.def\":1", 15, spec));
        CHECK(spec.defName == "my def.def" && spec.frame == 1);

        // 全部属性
        const char full[] = ">img:2:5 block mirror valign=bottom from-y=1 height=8 offset-y=2";
        CHECK(parseInlineImageTag(full, sizeof(full) - 1, spec));
        CHECK(spec.group == 2 && spec.frame == 5);
        CHECK(spec.isBlock && spec.mirror);
        CHECK(spec.valign == imageVAlign::Bottom);
        CHECK(spec.fromY == 1 && spec.sliceHeight == 8 && spec.offsetY == 2);

        // 第二段索引非法时按 ERA ReadEmlIntValue 默认 0，且不影响 group 解析
        inlineImageSpec badSecond;
        CHECK(parseInlineImageTag(">img:1:xyz", 10, badSecond));
        CHECK(badSecond.group == 1 && badSecond.frame == 0);

        // valign 大小写不敏感
        const char top[] = ">img valign=TOP";
        CHECK(parseInlineImageTag(top, sizeof(top) - 1, spec) && spec.valign == imageVAlign::Top);

        // 非法输入
        CHECK(!parseInlineImageTag(">", 1, spec));
        CHECK(!parseInlineImageTag("img", 3, spec));
        CHECK(!parseInlineImageTag("> ", 2, spec));
    }

    void testHasEmlFlag()
    {
        const char attrs[] = "block mirror=1 valign=top";
        constexpr std::size_t attrsLen = sizeof(attrs) - 1;
        CHECK(hasEmlFlag(attrs, attrsLen, "block", 5));
        CHECK(hasEmlFlag(attrs, attrsLen, "mirror", 6));
        CHECK(hasEmlFlag(attrs, attrsLen, "BLOCK", 5)); // 大小写不敏感
        CHECK(!hasEmlFlag(attrs, attrsLen, "from-y", 6));
        CHECK(!hasEmlFlag(attrs, attrsLen, "bloc", 4));
    }

    void testImageLayout()
    {
        // 图片占位宽度计入行宽：a(1) + img(4) + b(1) = 6
        std::vector<textLineStruct> lines;
        splitTextIntoLines(test_width{}, test_images{}, true, "a{~>img}b", 10, lines);
        CHECK(lines.size() == 1);
        if (lines.size() == 1)
        {
            CHECK(lines[0].line_width == 6);
            CHECK(lines[0].text == "a{~>img}b");
        }

        // 图片放不下时作为不可分割单元整体换行
        lines.clear();
        splitTextIntoLines(test_width{}, test_images{}, true, "aaaa{~>img}", 5, lines);
        CHECK(lines.size() == 2);
        if (lines.size() == 2)
        {
            CHECK(lines[0].text == "aaaa" && lines[0].line_width == 4);
            CHECK(lines[1].text == "{~>img}" && lines[1].line_width == 4);
        }

        // 预处理：图片生成锚点且不产生可见字符
        textLineStruct src;
        src.text = "{~>img}a";
        src.line_width = 5;

        cleanLine clean;
        preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, src, 0x00111111, 0x00222222, true, clean);
        CHECK(clean.text == "a");
        CHECK(clean.images.size() == 1);
        if (clean.images.size() == 1)
        {
            CHECK(clean.images[0].bytePos == 0);
            CHECK(clean.images[0].width == 4);
        }

        // 未知 DEF 解析失败：零宽跳过且不产生锚点
        textLineStruct src2;
        src2.text = "{~>unknown}a";
        src2.line_width = 1;

        cleanLine clean2;
        preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, src2, 0x00111111, 0x00222222, true, clean2);
        CHECK(clean2.text == "a");
        CHECK(clean2.images.empty());
    }

    void testBlockImageLayout()
    {
        // 空格分隔：abc / 图片行 / 额外占位行 / def（测试实现固定块级占 2 行）
        std::vector<textLineStruct> lines;
        splitTextIntoLines(test_width{}, test_images{}, true, "abc {~>img block} def", 30, lines);
        CHECK(lines.size() == 4);
        if (lines.size() == 4)
        {
            CHECK(lines[0].text == "abc" && lines[0].line_width == 3);
            CHECK(lines[1].text == "{~>img block}" && lines[1].line_width == 4);
            CHECK(lines[2].line_width == 0);
            CHECK(lines[3].text == "def" && lines[3].line_width == 3);
        }

        // 无空格紧邻：前缀片段与图片各自独占行
        lines.clear();
        splitTextIntoLines(test_width{}, test_images{}, true, "abc{~>img block}def", 30, lines);
        CHECK(lines.size() == 4);
        if (lines.size() == 4)
        {
            CHECK(lines[0].text == "abc");
            CHECK(lines[1].text == "{~>img block}");
            CHECK(lines[2].line_width == 0);
            CHECK(lines[3].text == "def");
        }
    }

    /** @brief 多国编码混合样本：合法多字节串 + 孤立/截断/连续 lead/伪标签/非法尾/填充 */
    const std::vector<std::string>& mixedEncodingSamples()
    {
        static const std::vector<std::string> samples = {
            std::string("\xD6\xD0\xCE\xC4\xB2\xE2\xCA\xD4", 8), // GBK 中文测试
            std::string("\xA4\xA4\xA4\xE5\xB4\xFA\xB8\xD5", 8), // Big5 中文測試
            std::string("\x82\xA0\x82\xA2\x82\xA4", 6),         // Shift-JIS あいう
            std::string("\xB0\xA1\xB3\xAA\xB4\xD9", 6),         // EUC-KR 가나다
            std::string("\xB0", 1),                             // 孤立首字节
            std::string("\x40", 1),                             // 孤立尾字节
            std::string("\x81\x81\x81", 3),                     // 连续首字节
            std::string("\x81\x7B\x7E", 3),                     // 尾字节凑出 "~"
            std::string("\xB0\x7F", 2),                         // 非法尾字节 0x7F
            std::string("\x8F\xA1", 2),                         // 其他 DBCS 首字节
            std::string(1, static_cast<char>(0xFF)),            // 0xFF 填充
        };
        return samples;
    }

    /**
     * @brief 对一段文本执行全部解析路径并断言数据自洽（不崩溃即通过）
     *
     * 覆盖：可见 token 遍历、多盒宽拆行（含超宽词逐字节路径）、颜色/图片预处理。
     */
    void checkParsingRobust(const std::string& text)
    {
        bool ok = true;

        int tokenWidth = 0;
        forEachVisibleChar(test_width{}, test_images{}, text.c_str(),
            [&](tokenType, int width, int /*bytes*/, const char* /*code*/, std::size_t /*codeLen*/)
            {
                tokenWidth += width;
                return true;
            });
        ok = ok && tokenWidth >= 0;

        const int boxWidths[] = { 8, 64 };
        for (int boxWidth : boxWidths)
        {
            std::vector<textLineStruct> lines;
            splitTextIntoLines(test_width{}, test_images{}, true, text.c_str(), boxWidth, lines);

            for (const textLineStruct& line : lines)
            {
                if (line.line_width < 0)
                    ok = false;

                cleanLine clean;
                preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, line,
                    0x00111111, 0x00222222, true, clean);

                if (clean.line_width < 0
                    || clean.advances.size() > clean.text.size()
                    || clean.text.size() > line.text.size()) // 纯净文本为原文子序列
                {
                    ok = false;
                }
                for (const colorStop& stop : clean.stops)
                {
                    if (stop.byte_pos > clean.text.size())
                        ok = false;
                }
                for (const imageAnchor& img : clean.images)
                {
                    if (img.bytePos > clean.text.size())
                        ok = false;
                }
            }
        }

        CHECK(ok);
    }

    void testMixedChatEncodings()
    {
        const auto& samples = mixedEncodingSamples();

        // 每种当前代码页都要能吃下其他编码的字节流（乱码可接受，崩溃不可）
        for (uint32_t page : { 936u, 950u, 932u, 949u })
        {
            extFont::InitEncodingTables(page);

            for (const std::string& sample : samples)
            {
                // 单样本 + 混合组合（拼接/空格/换行/颜色标签/图片标签间隔）
                const std::string texts[] = {
                    sample,
                    sample + " " + sample,
                    sample + "\n" + samples.back(),
                    "{~red}" + sample + "}",
                    "{~>img}" + sample,
                };
                for (const std::string& text : texts)
                    checkParsingRobust(text);
            }
        }

        // 恢复默认 GBK，避免影响后续用例
        extFont::InitEncodingTables(936);
    }

    void testMixedStringSequence()
    {
        const auto& samples = mixedEncodingSamples();

        // 模拟聊天消息连续到达：多国编码样本交替、重复多轮（缓存键反复切换）
        for (uint32_t page : { 936u, 950u, 932u, 949u })
        {
            extFont::InitEncodingTables(page);
            for (int round = 0; round < 3; ++round)
            {
                for (const std::string& sample : samples)
                    checkParsingRobust(sample);
            }
        }

        extFont::InitEncodingTables(936);
    }

    /** @brief 线性同余伪随机（固定种子，保证测试可复现） */
    uint32_t nextRandom(uint32_t& state)
    {
        state = state * 1664525u + 1013904223u;
        return state;
    }

    void testRobustnessRandomInput()
    {
        // 固定种子随机字节流（避开 NUL）：布局核心不得崩溃且数据自洽
        uint32_t seed = 0x12345678u;
        for (int iter = 0; iter < 50; ++iter)
        {
            const std::size_t len = nextRandom(seed) % 96;
            std::string text;
            text.reserve(len);
            for (std::size_t i = 0; i < len; ++i)
                text.push_back(static_cast<char>(1 + nextRandom(seed) % 255));

            int tokenWidth = 0;
            forEachVisibleChar(test_width{}, test_images{}, text.c_str(),
                [&](tokenType, int width, int /*bytes*/, const char* /*code*/, std::size_t /*codeLen*/)
                {
                    tokenWidth += width;
                    return true;
                });
            CHECK(tokenWidth >= 0);

            std::vector<textLineStruct> lines;
            splitTextIntoLines(test_width{}, test_images{}, true, text.c_str(), 16, lines);
            for (const textLineStruct& line : lines)
            {
                CHECK(line.line_width >= 0);

                cleanLine clean;
                preprocessLine(test_width{}, test_colors_eml{}, test_images{}, true, line,
                    0x00111111, 0x00222222, true, clean);
                CHECK(clean.line_width >= 0);
                CHECK(clean.advances.size() <= clean.text.size()); // 每个步进至少对应 1 字节
            }
        }
    }

    /** @brief 写入临时文件（内容为 UTF-8 字节；失败返回 false） */
    bool writeTempFile(const char* content, wchar_t (&path)[MAX_PATH])
    {
        wchar_t tempDir[MAX_PATH] = {};
        if (::GetTempPathW(MAX_PATH, tempDir) == 0)
            return false;
        if (::GetTempFileNameW(tempDir, L"h3c", 0, path) == 0)
            return false;

        const HANDLE file = ::CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return false;

        DWORD written = 0;
        const BOOL ok = ::WriteFile(file, content, static_cast<DWORD>(std::strlen(content)),
            &written, nullptr);
        ::CloseHandle(file);
        return ok != FALSE;
    }

    void testConfigParsing()
    {
        const char toml[] =
            "[General]\n"
            "TextColor = false\n"
            "DebugLog = true\n"
            "ChatInput = false\n"
            "CodePage = 950\n"
            "[MessageBox]\n"
            "BoxWidthMin = 300\n"
            "BoxWidthMax = 800\n"
            "[TextColor]\n"
            "Red = 0xFF0000\n"
            "SkyBlue = 0x87CEEB\n"
            "[[Fonts]]\n"
            "Name = \"MEDFONT.FNT\"\n"
            "ExtFont = \"SimSun\"\n"
            "Height = 16\n"
            "Width = 16\n"
            "PreloadCommon = true\n"
            "[[Fonts]]\n"
            "Name = \"tiny.fnt\"\n"
            "ExtFont = \"微软雅黑\"\n"
            "Height = 12\n"
            "Width = 12\n"
            "FallbackFonts = []\n"
            "[[Fonts]]\n"
            "Name = \"smalfont.fnt\"\n"
            "ExtFont = \"SimSun\"\n"
            "Height = 12\n"
            "Width = 12\n"
            "FallbackFonts = [\"Arial\", \"MS Gothic\"]\n"
            "[[Fonts]]\n"
            "Name = \"bad.fnt\"\n"
            "Height = 0\n";

        wchar_t path[MAX_PATH] = {};
        const bool wrote = writeTempFile(toml, path);
        CHECK(wrote);
        if (!wrote)
            return;

        const pluginConfig cfg = loadPluginConfig(path);
        ::DeleteFileW(path);

        CHECK(!cfg.textColor);
        CHECK(cfg.debugLog);
        CHECK(!cfg.chatInput);
        CHECK(cfg.codePage == 950);
        CHECK(cfg.boxWidthMin == 300);
        CHECK(cfg.boxWidthMax == 800);
        CHECK(cfg.fonts.size() == 3); // Height=0 的条目被跳过
        CHECK(cfg.namedColors.size() == 2);

        if (cfg.fonts.size() == 3)
        {
            CHECK(cfg.fonts[0].name == "medfont.fnt"); // 字体名小写化
            CHECK(cfg.fonts[0].preloadCommon);
            CHECK(cfg.fonts[0].originalAscii);         // 未配置项的默认值
            CHECK(!cfg.fonts[0].fallbackFonts.empty()); // 未配置 FallbackFonts 使用默认回退链
            CHECK(cfg.fonts[0].fallbackFonts.front() == "Microsoft YaHei");
            CHECK(cfg.fonts[1].name == "tiny.fnt");
            CHECK(cfg.fonts[1].face == "微软雅黑");   // 中文字体名按 UTF-8 原样保留
            CHECK(cfg.fonts[1].fallbackFonts.empty()); // 显式空数组关闭回退
            CHECK(cfg.fonts[2].name == "smalfont.fnt");
            CHECK(cfg.fonts[2].fallbackFonts.size() == 2);
            if (cfg.fonts[2].fallbackFonts.size() == 2)
            {
                CHECK(cfg.fonts[2].fallbackFonts[0] == "Arial");
                CHECK(cfg.fonts[2].fallbackFonts[1] == "MS Gothic");
            }
        }

        bool foundRed = false;
        bool foundSkyBlue = false;
        for (const auto& [name, rgb] : cfg.namedColors)
        {
            if (name == "red" && rgb == 0xFF0000)
                foundRed = true;
            if (name == "skyblue" && rgb == 0x87CEEB)
                foundSkyBlue = true;
        }
        CHECK(foundRed);
        CHECK(foundSkyBlue);
    }

    void testConfigMissingFile()
    {
        // 文件缺失：返回默认配置（fonts 为空、codePage 0、开关默认值）
        const pluginConfig cfg = loadPluginConfig(L"Z:\\h3cn_nonexistent.toml");
        CHECK(cfg.fonts.empty());
        CHECK(cfg.codePage == 0);
        CHECK(cfg.textColor);
        CHECK(!cfg.debugLog);
        CHECK(cfg.chatInput);
        CHECK(cfg.boxWidthMax == -1);
    }

    /** @brief UTF-8 字体名 → UTF-16 转换（ExtFont 中英文名统一入口） */
    void testUtf8FontNames()
    {
        std::wstring wide;
        CHECK(utf8ToWideString("Microsoft YaHei", wide) && wide == L"Microsoft YaHei");
        CHECK(utf8ToWideString("微软雅黑", wide) && wide == L"\u5FAE\u8F6F\u96C5\u9ED1");
        CHECK(utf8ToWideString("宋体", wide) && wide == L"\u5B8B\u4F53");

        // 空串 / nullptr / 非法 UTF-8 均失败并清空输出
        CHECK(!utf8ToWideString("", wide) && wide.empty());
        CHECK(!utf8ToWideString(nullptr, wide) && wide.empty());
        CHECK(!utf8ToWideString("\xFF\xFE", wide) && wide.empty());
        CHECK(!utf8ToWideString("\xE5\xBE", wide) && wide.empty()); // 截断的多字节序列
    }

    /** @brief 枚举系统字体家族（为依赖字体存在性的条件测试提供依据） */
    bool fontFamilyInstalled(const wchar_t* face)
    {
        bool found = false;
        LOGFONTW lf = {};
        lf.lfCharSet = DEFAULT_CHARSET;
        wcsncpy_s(lf.lfFaceName, face, _TRUNCATE);
        HDC dc = ::GetDC(nullptr);
        if (!dc)
            return false;
        const auto callback = [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM param) -> int
        {
            *reinterpret_cast<bool*>(param) = true;
            return 0;
        };
        ::EnumFontFamiliesExW(dc, &lf, callback, reinterpret_cast<LPARAM>(&found), 0);
        ::ReleaseDC(nullptr, dc);
        return found;
    }

    /**
     * @brief 字形后端：DirectWrite 优先、GDI 兜底，字宽与 GDI 语义对齐
     *
     * 旧系统的 GDI 回退路径始终可创建；DirectWrite 在不可用（无 dwrite.dll、
     * 初始化失败）时仅打印跳过，不判失败。
     */
    void testGlyphRasterizer()
    {
        glyphRasterizerConfig config;
        config.font_name = "SimSun";
        config.height_px = 16;
        config.bold = false;
        config.anti_alias = true;
        config.margin_left = 0;
        config.margin_right = 0;
        config.margin_bottom = 0;
        config.buffer_width = 16;
        config.buffer_height = 16;

        // GDI 兜底后端在任意 Windows 上都能创建并初始化（字体缺失时由系统字体映射替代）
        auto gdi = createGdiGlyphRasterizer();
        CHECK(gdi != nullptr);
        CHECK(gdi && gdi->Initialize(config));
        CHECK(gdi && gdi->GetRequiredHeight() == 16); // 宋体 16px：行高恰好等于 em

        // 平台工厂必须给出后端对象（DirectWrite 可用时优先，否则 GDI）
        auto preferred = createGlyphRasterizer();
        CHECK(preferred != nullptr);

        auto dwrite = createDWriteGlyphRasterizer();
        if (!dwrite || !dwrite->Initialize(config))
        {
            std::printf("SKIP: DirectWrite 不可用，当前系统走 GDI 回退路径\n");
            return;
        }
        CHECK(dwrite->GetRequiredHeight() == 16);

        std::vector<uint8_t> dw(16 * 16, 0);
        CHECK(dwrite->RenderGlyph(L'\u4E2D', dw.data()));
        bool nonEmpty = false;
        for (uint8_t alpha : dw)
            nonEmpty = nonEmpty || alpha != 0;
        CHECK(nonEmpty);

        // DWrite 与 GDI 的步进宽度一致（16px 宋体：汉字全角 16）
        CHECK(dwrite->GetAdvanceWidth(L'\u4E2D') == 16);
        CHECK(gdi->GetAdvanceWidth(L'\u4E2D') == dwrite->GetAdvanceWidth(L'\u4E2D'));
        CHECK(gdi->GetAdvanceWidth(L'A') == dwrite->GetAdvanceWidth(L'A'));

        // 缺失字形：RenderGlyph 返回 false 时也必须清零输出缓冲
        bool checkedMissing = false;
        for (wchar_t ch : { L'\uE000', L'\uFDD0', L'\uFFFE' })
        {
            std::vector<uint8_t> buffer(16 * 16, 0xCC);
            if (!dwrite->RenderGlyph(ch, buffer.data()))
            {
                bool allZero = true;
                for (uint8_t alpha : buffer)
                    allZero = allZero && alpha == 0;
                CHECK(allZero);
                checkedMissing = true;
                break;
            }
        }
        if (!checkedMissing)
            std::printf("SKIP: 未找到当前字体缺失的字形样本\n");

        // 微软雅黑：ascent+descent 大于 em 的字体，字号须与 GDI 的负 lfHeight
        // 语义（em 高度）一致，否则字形与步进宽度会明显偏小（回归）
        if (fontFamilyInstalled(L"Microsoft YaHei"))
        {
            glyphRasterizerConfig yahei = config;
            yahei.font_name = "Microsoft YaHei";
            auto dwriteYh = createDWriteGlyphRasterizer();
            auto gdiYh = createGdiGlyphRasterizer();
            if (dwriteYh && gdiYh && dwriteYh->Initialize(yahei) && gdiYh->Initialize(yahei))
            {
                CHECK(dwriteYh->GetAdvanceWidth(L'A') == gdiYh->GetAdvanceWidth(L'A'));
                CHECK(dwriteYh->GetAdvanceWidth(L'g') == gdiYh->GetAdvanceWidth(L'g'));
                CHECK(dwriteYh->GetAdvanceWidth(L'\u4E2D') == gdiYh->GetAdvanceWidth(L'\u4E2D'));

                // GDI 兼容行高（tmHeight）：微软雅黑 16px em 为 21px，大于 em
                CHECK(dwriteYh->GetRequiredHeight() == 21);
                CHECK(gdiYh->GetRequiredHeight() == 21);

                // 中文字体名（UTF-8）：DirectWrite 应能解析“微软雅黑”
                glyphRasterizerConfig yaheiCn = yahei;
                yaheiCn.font_name = "微软雅黑";
                auto dwriteCn = createDWriteGlyphRasterizer();
                CHECK(dwriteCn && dwriteCn->Initialize(yaheiCn));
                if (dwriteCn)
                {
                    CHECK(dwriteCn->GetAdvanceWidth(L'\u4E2D') == dwriteYh->GetAdvanceWidth(L'\u4E2D'));
                    std::vector<uint8_t> cn(16 * 16, 0);
                    CHECK(dwriteCn->RenderGlyph(L'\u4E2D', cn.data()));
                    bool nonEmptyCn = false;
                    for (uint8_t alpha : cn)
                        nonEmptyCn = nonEmptyCn || alpha != 0;
                    CHECK(nonEmptyCn);
                }

                // GDI 只能识别当前系统语言下的字体面名称：中文名可用时再断言
                if (fontFamilyInstalled(L"微软雅黑"))
                {
                    glyphRasterizerConfig yaheiCnGdi = yahei;
                    yaheiCnGdi.font_name = "微软雅黑";
                    auto gdiCn = createGdiGlyphRasterizer();
                    CHECK(gdiCn && gdiCn->Initialize(yaheiCnGdi));
                    if (gdiCn)
                    {
                        CHECK(gdiCn->GetAdvanceWidth(L'\u4E2D') == gdiYh->GetAdvanceWidth(L'\u4E2D'));
                        CHECK(gdiCn->GetRequiredHeight() == 21);
                    }
                }
            }
        }
    }

    /**
     * @brief 字体缺字回退链：主字体（Arial）无汉字时，由回退字体（SimSun）渲染与测量
     */
    void testGlyphFallback()
    {
        if (!fontFamilyInstalled(L"Arial") || !fontFamilyInstalled(L"SimSun"))
        {
            std::printf("SKIP: 未安装 Arial/SimSun，跳过字体回退测试\n");
            return;
        }

        glyphRasterizerConfig config;
        config.font_name = "Arial";
        config.height_px = 16;
        config.bold = false;
        config.anti_alias = true;
        config.margin_left = 0;
        config.margin_right = 0;
        config.margin_bottom = 0;
        config.buffer_width = 16;
        config.buffer_height = 16;
        config.fallback_fonts = { "SimSun" };

        auto dwrite = createDWriteGlyphRasterizer();
        if (dwrite && dwrite->Initialize(config))
        {
            std::vector<uint8_t> alpha(16 * 16, 0);
            CHECK(dwrite->RenderGlyph(L'\u4E2D', alpha.data()));
            bool nonEmpty = false;
            for (uint8_t value : alpha)
                nonEmpty = nonEmpty || value != 0;
            CHECK(nonEmpty);
            CHECK(dwrite->GetAdvanceWidth(L'\u4E2D') > 0);
        }

        auto gdi = createGdiGlyphRasterizer();
        CHECK(gdi && gdi->Initialize(config));
        if (gdi)
        {
            std::vector<uint8_t> alpha(16 * 16, 0);
            CHECK(gdi->RenderGlyph(L'\u4E2D', alpha.data()));
            bool nonEmpty = false;
            for (uint8_t value : alpha)
                nonEmpty = nonEmpty || value != 0;
            CHECK(nonEmpty);
            CHECK(gdi->GetAdvanceWidth(L'\u4E2D') > 0);
        }
    }

    /**
     * @brief extFont 自动行高：ascent+descent > em 的字体（微软雅黑）不再被裁剪
     *
     * 按 Height=16 加载微软雅黑时，有效字形高度应自动扩展到 GDI 行高 21px；
     * 得到的字形须与显式加大 MarginBottom 后的前 21 行逐像素一致（未被裁剪）。
     */
    void testExtFontAutoHeight()
    {
        if (!fontFamilyInstalled(L"Microsoft YaHei"))
        {
            std::printf("SKIP: 未安装 Microsoft YaHei，跳过自动行高测试\n");
            return;
        }

        extFont compact("Microsoft YaHei", 16, 16, false, true, 0, 0, 0, 0, false, false, false);
        CHECK(compact.IsLoaded());
        if (!compact.IsLoaded())
            return;
        CHECK(compact.EffectiveHeight() == 21);
        CHECK(compact.margin_bottom == 0); // 配置值不变，仅有效高度自动扩展

        // MarginBottom 仍是在自动行高基础上额外加高
        extFont extra("Microsoft YaHei", 16, 16, false, true, 0, 0, 8, 0, false, false, false);
        CHECK(extra.IsLoaded());
        if (extra.IsLoaded())
        {
            CHECK(extra.EffectiveHeight() == 24);
            for (wchar_t ch : { L'g', L'\u4E2D', L'\u6C38', L'\u56FD', L'\uFF0C' })
            {
                const uint8_t* a = compact.GetGlyphAlpha(ch);
                const uint8_t* b = extra.GetGlyphAlpha(ch);
                CHECK(a != nullptr && b != nullptr);
                if (!a || !b)
                    continue;

                bool same = true;
                for (int y = 0; y < compact.EffectiveHeight() && same; ++y)
                {
                    same = std::memcmp(a + static_cast<std::size_t>(y) * compact.glyph_width,
                        b + static_cast<std::size_t>(y) * extra.glyph_width,
                        static_cast<std::size_t>(compact.glyph_width)) == 0;
                }
                CHECK(same); // 自动加高后的字形完整（与更高缓冲的前段逐像素一致）
            }
        }

        // 行高恰好等于 em 的字体不受影响
        extFont sun("SimSun", 16, 16, false, true, 0, 0, 0, 0, false, false, false);
        CHECK(sun.IsLoaded());
        CHECK(sun.EffectiveHeight() == 16);

        // 中文字体名（UTF-8）应能加载出同一款字体
        if (fontFamilyInstalled(L"微软雅黑"))
        {
            extFont cn("微软雅黑", 16, 16, false, true, 0, 0, 0, 0, false, false, false);
            CHECK(cn.IsLoaded());
            CHECK(cn.EffectiveHeight() == compact.EffectiveHeight());
        }
    }

    /**
     * @brief PreloadCommon：常用双字节字符/单字节扩展字符与阴影掩膜确实进入缓存
     *
     * 回归点：
     *   - CP932 单字节 0xA1 必须按 Unicode U+FF61 预渲染，而不是按字节值 U+00A1
     *   - 常用双字节区（GBK 一级字库）在编码表就绪后必须被预渲染
     *   - DrawShadow 字体的阴影掩膜也应预热，避免首次绘制再做逐像素合成
     */
    void testExtFontPreload()
    {
        // CP932 单字节扩展字符：0xA1 → U+FF61（半角片假名）
        extFont::InitEncodingTables(932);
        extFont cp932("SimSun", 16, 16, false, true, 0, 0, 0, 0, false, false, true);
        CHECK(cp932.IsLoaded());
        if (cp932.IsLoaded())
        {
            CHECK(extFont::SingleByteToWchar(0xA1) == 0xFF61);
            CHECK(cp932.IsAdvanceCached(0xFF61));
            CHECK(!cp932.IsAdvanceCached(0x00A1));
            CHECK(cp932.IsAdvanceCached(L'A')); // 全系统字体模式：ASCII 也被预缓存
        }

        // GBK：常用汉字（中 D6D0）应被预渲染；阴影掩膜同步预热
        extFont::InitEncodingTables(936);
        extFont gbk("SimSun", 16, 16, false, true, 0, 0, 0, 0, true, true, true);
        CHECK(gbk.IsLoaded());
        if (gbk.IsLoaded())
        {
            const wchar_t zhong = extFont::DBCSToWchar(0xD6, 0xD0);
            CHECK(zhong == 0x4E2D);
            CHECK(gbk.IsAdvanceCached(zhong));
            CHECK(gbk.IsGlyphCached(zhong));
            CHECK(gbk.IsShadowCached(zhong));
            // CP936 欧元符号 0x80 → U+20AC 也是单字节扩展字符
            CHECK(extFont::SingleByteToWchar(0x80) == 0x20AC);
            CHECK(gbk.IsAdvanceCached(0x20AC));
            // OriginalAscii：ASCII 走原版位图，不浪费缓存
            CHECK(!gbk.IsAdvanceCached(L'A'));
            CHECK(!gbk.IsShadowCached(L'A'));
        }

        // 恢复默认测试代码页，避免影响其它测试
        extFont::InitEncodingTables(936);
    }

    /** @brief 字形 alpha 包围盒头：非空字形有有效 16 位坐标，空白字形为哨兵 */
    void testGlyphBoundsHeader()
    {
        extFont font("SimSun", 16, 16, false, true, 0, 0, 0, 0, false, false, false);
        CHECK(font.IsLoaded());
        if (!font.IsLoaded())
            return;

        const uint8_t* glyph = font.GetGlyphAlpha(L'A');
        CHECK(glyph != nullptr);
        if (glyph)
        {
            uint32_t lo = 0, hi = 0;
            std::memcpy(&lo, glyph - extFont::GlyphHeaderBytes, sizeof(lo));
            std::memcpy(&hi, glyph - 4, sizeof(hi));
            CHECK(hi != extFont::GlyphBoundsEmpty);
            const int minX = static_cast<int>(lo & 0xFFFFu);
            const int minY = static_cast<int>((lo >> 16) & 0xFFFFu);
            const int maxX = static_cast<int>(hi & 0xFFFFu);
            const int maxY = static_cast<int>((hi >> 16) & 0xFFFFu);
            CHECK(minX <= maxX && maxX < font.glyph_width);
            CHECK(minY <= maxY && maxY < font.EffectiveHeight());
        }

        const uint8_t* space = font.GetGlyphAlpha(L' ');
        CHECK(space != nullptr);
        if (space)
        {
            uint32_t hi = 0;
            std::memcpy(&hi, space - 4, sizeof(hi));
            CHECK(hi == extFont::GlyphBoundsEmpty);
        }
    }

} // namespace

int main()
{
    // 编码表按默认 GBK 初始化（与生产默认配置一致）
    extFont::InitEncodingTables(936);

    testIsSingleByte();
    testIsDBCSLeadByte();
    testRgb888ToRgb565();
    testFontColorIndex();
    testEraColorParsing();
    testEraMarkupNormalize();
    testEncodingTables();
    testLegacyEncodings();
    testChatDbcsBoundaries();
    testChatCommitConversion();
    testChatInsertText();
    testChatEditKeys();
    testSplitWords();
    testSplitCJK();
    testSplitLongCJKWordFill();
    testSplitExplicitNewline();
    testWrappedLineMetrics();
    testEraNormalizedLayout();
    testEmlTextTagKeepsColor();
    testPngAlphaCrop();
    testSplitColorCodeWidth();
    testPreprocessColors();
    testColorDisabled();
    testUpdateColorState();
    testEmlAlign();
    testAlignInherit();
    testParseHexColorCode();
    testFindEmlAttr();
    testEmlTagSkipping();
    testPreprocessEml();
    testParseInlineImageTag();
    testHasEmlFlag();
    testImageLayout();
    testBlockImageLayout();
    testMixedChatEncodings();
    testMixedStringSequence();
    testRobustnessRandomInput();
    testConfigParsing();
    testConfigMissingFile();
    testUtf8FontNames();
    testGlyphRasterizer();
    testGlyphFallback();
    testExtFontAutoHeight();
    testExtFontPreload();
    testGlyphBoundsHeader();

    std::printf("H3CNTests: %d checks, %d failures\n", gChecks, gFailures);
    return (gFailures == 0) ? 0 : 1;
}
