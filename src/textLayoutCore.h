//===----------------------------------------------------------------------===//
// 布局核心算法（模板，与游戏字体解耦）
//
// 生产环境由 textLayout.cpp 注入基于 extFont 的测宽与颜色解析实现；
// 测试通过注入固定实现直接验证拆行与颜色码解析逻辑。
//===----------------------------------------------------------------------===//

#pragma once

#include "H3FontExtension.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace H3FontExtension
{
    /** @brief 向行缓冲注入行对齐标签（自动折行时继承对齐状态，供下一行预处理解析） */
    inline void appendAlignTag(std::string& buf, int align)
    {
        switch (align)
        {
        case font::LEFT_JUSTIFIED:   buf.append("{~text align=left}");   break;
        case font::CENTER_JUSTIFIED: buf.append("{~text align=center}"); break;
        case font::RIGHT_JUSTIFIED:  buf.append("{~text align=right}");  break;
        }
    }

    /**
     * @brief 遍历文本中所有"可见 token"，自动跳过颜色码与 EML 标签
     *
     * 控制标记格式：
     *   - {~ColorName} / {~#RRGGBB} / {~RRGGBBAA}  颜色标签
     *   - {~text color=... align=...}              EML 复合标签
     *   - {~>defname[:group:frame] ...}            EML 内嵌 DEF 图片标签
     *     通过 imageWidth 注入实现计算占位宽度，回调收到 tokenType::IMAGE
     *   - { / }                                    高亮切换（{ 进入高亮，} 恢复默认）
     *
     * 这些控制字符在遍历中被跳过，回调只接收实际可见字符与图片 token。
     *
     * @param widthOf   单字符测宽实现
     * @param imageWidth 图片度量实现：imageWidth(code, len, out)（code 以 '>' 起始，失败返回 false）
     * @param szText    输入文本（以 '\0' 结尾）
     * @param fn        回调：fn(tokenType type, int width, int charBytes, const char* code, std::size_t codeLen) -> bool
     *                  图片 token 的 code/codeLen 为标签内容（'>' 起始），其他 token 为 nullptr/0；
     *                  返回 false 可提前终止遍历（图片 token 中断时会先消费 '}' 再返回）
     * @return          遍历结束时的指针位置（调用方可用于恢复 szText 推进）
     */
    template<typename WidthOf, typename ImageWidth, typename Func>
    const char* forEachVisibleChar(const WidthOf& widthOf, const ImageWidth& imageWidth, const char* szText, Func&& fn)
    {
        while (*szText)
        {
            uint8_t code = static_cast<uint8_t>(*szText);

            // -------- 跳过颜色码 / EML 标签 --------
            if (code == '{' || code == '}')
            {
                if (code == '{' && *(szText + 1) == '~')
                {
                    const char* const tagStart = szText;
                    szText += 2; // 跳过 "{~"
                    // 标签一律以 '}' 结尾；换行作为兜底终止，避免损坏的标签吞噬后续文本。
                    // 注意：EML 属性（{~text color=Red}）含空格，不能以空格作为终止条件
                    while (*szText && *szText != '}' && *szText != '\n')
                        ++szText;

                    const std::size_t codeLen = static_cast<std::size_t>(szText - tagStart - 2);
                    if (codeLen > 0 && tagStart[2] == '>')
                    {
                        // 内嵌图片：宽度按占位计算，交回调处理（不可分割 token）
                        imageTokenMetrics info;
                        if (imageWidth(tagStart + 2, codeLen, info))
                        {
                            const int charBytes = static_cast<int>((*szText == '}') ? (szText - tagStart + 1)
                                                                                     : (szText - tagStart));
                            if (!fn(tokenType::IMAGE, info.width, charBytes, tagStart + 2, codeLen))
                            {
                                // 回调要求中断（如块级图片独立成词）：先消费 '}' 再返回
                                if (*szText == '}')
                                    ++szText;
                                return szText;
                            }
                        }
                    }

                    if (*szText == '}') // 跳过 '}'
                        ++szText;
                    continue;
                }
                ++szText;
                continue;
            }

            // -------- 换行 --------
            if (code == '\n')
            {
                if (!fn(tokenType::NEWLINE, 0, 1, nullptr, 0))
                    return szText;
                ++szText;
                continue;
            }

            // -------- 空格 --------
            if (code == ' ')
            {
                const int spaceW = widthOf(L' ');
                if (!fn(tokenType::SPACE, spaceW, 1, nullptr, 0))
                    return szText;
                ++szText;
                continue;
            }

            // -------- 单字节字符 --------
            if (isSingleByte(code))
            {
                const wchar_t wch = extFont::SingleByteToWchar(code);
                const int charW = widthOf(wch);
                if (!fn(tokenType::SINGLE_BYTE, charW, 1, nullptr, 0))
                    return szText;
                ++szText;
                continue;
            }

            // -------- 双字节字符 --------
            uint8_t nc = static_cast<uint8_t>(*(szText + 1));
            if (isDBCSLeadByte(code, nc))
            {
                const wchar_t wch = extFont::DBCSToWchar(code, nc);
                const int charW = widthOf(wch);
                if (!fn(tokenType::DOUBLE_BYTE, charW, 2, nullptr, 0))
                    return szText;
                szText += 2;
            }
            else
            {
                ++szText; // 无效的双字节首字节，跳过
            }
        }
        return szText;
    }

    /**
     * @brief 增量更新颜色与对齐状态（扫描追加到行缓冲的内容）
     *
     * 追踪 {~...} / { / } 的状态变化，维护"当前行末尾活跃的颜色与对齐状态"，
     * 供折行时向下一行继承。相比每次折行重扫整个行缓冲（O(n²)），
     * 增量扫描只处理新追加的片段，总复杂度 O(n)。
     *
     * @param p               扫描起点
     * @param end             扫描终点
     * @param activeTag       [in/out] 活跃的自定义颜色标签（含大括号）
     * @param highlightActive [in/out] 活跃的高亮状态
     * @param activeAlign     [in/out] 活跃的行对齐（font::EJustify；-1 = 默认）
     */
    inline void updateColorState(bool colorEnabled, const char* p, const char* end,
        std::string& activeTag, bool& highlightActive, int& activeAlign)
    {
        while (p < end)
        {
            const uint8_t b = static_cast<uint8_t>(*p);

            // 跳过双字节 GBK 字符，避免第二字节碰巧为 0x7B/0x7D 造成误判
            if (!isSingleByte(b) && (p + 1 < end))
            {
                const uint8_t nb = static_cast<uint8_t>(*(p + 1));
                if (isDBCSLeadByte(b, nb))
                {
                    p += 2;
                    continue;
                }
            }

            if (*p == '{' && (p + 1 < end) && *(p + 1) == '~')
            {
                // 自定义颜色标签 {~ColorName}：颜色关闭时等同高亮 {
                const char* start = p;
                p += 2;
                while (p < end && *p != '}')
                    ++p;

                const char* const contentEnd = p; // 标签内容结束（不含 '}'）
                if (p < end && *p == '}')
                    ++p;

                // 内嵌图片标签 {~>...}：不影响颜色/对齐状态
                const bool isImage = (p - start > 2) && start[2] == '>';
                if (isImage)
                {
                    // 保持当前状态
                }
                else
                {
                    // align 属性独立于颜色开关（ERA 语义：颜色标签也可携带 align）
                    const int tagAlign = parseEmlAlign(start + 2,
                        static_cast<std::size_t>(contentEnd - start - 2));
                    if (tagAlign >= 0)
                        activeAlign = tagAlign;

                    if (colorEnabled)
                    {
                        activeTag.assign(start, p - start);
                        highlightActive = false;
                    }
                    else
                    {
                        highlightActive = true;
                        activeTag.clear();
                    }
                }
            }
            else if (*p == '{')
            {
                highlightActive = true;
                activeTag.clear();
                ++p;
            }
            else if (*p == '}')
            {
                // ERA 语义：'}' 关闭属性块，颜色/对齐恢复默认
                highlightActive = false;
                activeTag.clear();
                activeAlign = -1;
                ++p;
            }
            else
            {
                ++p;
            }
        }
    }

    /**
     * @brief 将一行原始文本（含颜色码）预处理为 cleanLine
     *
     * 剥离所有颜色控制字符 {~...} / { / }，生成纯可见字符序列，
     * 同时将颜色变更信息记录为 colorStop 列表、内嵌图片记录为 imageAnchor 列表。
     *
     * @param widthOf       字体（用于测量每个字符的步进宽度）
     * @param resolveColor   颜色解析实现
     * @param collectImage   内嵌图片锚点收集实现：collectImage(code, len, anchor) -> bool
     *                       （code 以 '>' 起始；返回 false 表示解析/加载失败，按零宽跳过）
     * @param colorEnabled   颜色功能开关
     * @param src            原始拆行结果（含颜色码）
     * @param default_color   默认渲染颜色（当前色深格式）
     * @param highlight_color { } 切换的高亮颜色
     * @param is32bit        当前是否为 32 位色深模式
     * @param dst            [out] 预处理结果
     */
    template<typename WidthOf, typename ColorResolver, typename ImageCollector>
    void preprocessLine(const WidthOf& widthOf, const ColorResolver& resolveColor, const ImageCollector& collectImage,
        bool colorEnabled, const textLineStruct& src, uint32_t default_color, uint32_t highlight_color, bool is32bit, cleanLine& dst)
    {
        dst.line_width = src.line_width;
        dst.text.clear();
        dst.align = -1;
        dst.stops.clear();
        dst.stops.reserve(4); // 典型行的颜色切换次数很少，避免小规模多次扩容
        dst.advances.clear();
        dst.images.clear();
        dst.glyphs.clear();

        if (src.line_width == 0)
            return;

        const std::string& raw = src.text;
        const std::size_t len = raw.size();

        // 预分配：clean text 最多和 raw 一样长，通常更短
        dst.text.reserve(len);
        dst.advances.reserve(len);

        uint32_t curColor = default_color;
        uint8_t curAlpha = 255;

        // 行对齐跟踪：ERA 语义取行首文本块的对齐（行首 = 第一个可见字符所在块），
        // 行中间的对齐标签不影响本行，仅通过拆行状态继承到后续行
        int curAlign = -1;
        bool alignLocked = false;
        auto setAlign = [&](int align)
        {
            curAlign = align;
            if (!alignLocked)
                dst.align = align;
        };

        for (std::size_t i = 0; i < len; )
        {
            const uint8_t code = static_cast<uint8_t>(raw[i]);

            // ============ '{' —— 进入高亮、自定义颜色或内嵌图片 ============
            if (code == '{')
            {
                uint32_t newColor = highlight_color;
                uint8_t newAlpha = 255;
                ++i;

                if (i < len && raw[i] == '~')
                {
                    ++i;
                    const std::size_t codeStart = i;
                    while (i < len && raw[i] != '}')
                        ++i;

                    const std::size_t codeLen = i - codeStart;

                    // 内嵌图片标签 {~>...}：记录锚点，不产生字符、不改变颜色状态
                    if (codeLen > 0 && raw[codeStart] == '>')
                    {
                        imageAnchor anchor;
                        anchor.bytePos = dst.text.size();
                        if (collectImage(raw.data() + codeStart, codeLen, anchor))
                            dst.images.push_back(std::move(anchor));

                        if (i < len && raw[i] == '}')
                            ++i;
                        continue;
                    }

                    // align 属性：颜色标签（{~red align=center}）与 EML 复合标签均生效；
                    // {~}（空标签）关闭属性块，恢复默认对齐
                    if (codeLen == 0)
                        setAlign(-1);
                    else if (const int tagAlign = parseEmlAlign(raw.data() + codeStart, codeLen); tagAlign >= 0)
                        setAlign(tagAlign);

                    // 仅在颜色功能开启时解析自定义颜色值，否则等同高亮 {
                    if (colorEnabled)
                    {
                        // EML {~text align=...} 未带 color 属性时保持当前颜色（ERA 语义），
                        // 不能回退为默认色；只有 color 属性存在时才改变颜色。
                        bool keepCurrentColor = false;
                        if (isEmlTextTag(raw.data() + codeStart, codeLen))
                        {
                            const char* colorValue = nullptr;
                            std::size_t colorValueLen = 0;
                            keepCurrentColor = !findEmlAttr(raw.data() + codeStart + 4, codeLen - 4,
                                "color", 5, colorValue, colorValueLen);
                        }

                        // 颜色码解析交由注入实现（生产：命名颜色表 / #RRGGBB；测试：固定表）
                        if (keepCurrentColor)
                        {
                            newColor = curColor;
                            newAlpha = curAlpha;
                        }
                        else
                        {
                            newColor = resolveColor(raw.data() + codeStart, codeLen, default_color, is32bit);
                            newAlpha = colorCodeAlpha(raw.data() + codeStart, codeLen);
                        }
                    }

                    // 跳过 '}'
                    if (i < len && raw[i] == '}')
                        ++i;
                }

                if (newColor != curColor || newAlpha != curAlpha)
                {
                    curColor = newColor;
                    curAlpha = newAlpha;
                    dst.stops.push_back({ dst.text.size(), curColor, curAlpha });
                }
                continue;
            }

            // ============ '}' —— 恢复默认颜色与对齐 ============
            if (code == '}')
            {
                if (curColor != default_color || curAlpha != 255)
                {
                    curColor = default_color;
                    curAlpha = 255;
                    dst.stops.push_back({ dst.text.size(), curColor, curAlpha });
                }
                setAlign(-1);
                ++i;
                continue;
            }

            // ============ 可见字符：拷贝到 clean text（同时预计算步进宽度） ============
            // 首个可见字符出现后锁定行对齐（行首块语义）
            alignLocked = true;

            if (isSingleByte(code))
            {
                dst.text.push_back(static_cast<char>(code));
                dst.advances.push_back(static_cast<uint16_t>(
                    widthOf(extFont::SingleByteToWchar(code))));
                ++i;
            }
            else
            {
                // 双字节字符：先检查下一字节是否存在且有效
                if (i + 1 < len)
                {
                    const uint8_t nextCode = static_cast<uint8_t>(raw[i + 1]);
                    if (isDBCSLeadByte(code, nextCode))
                    {
                        dst.text.push_back(raw[i]);
                        dst.text.push_back(raw[i + 1]);
                        dst.advances.push_back(static_cast<uint16_t>(
                            widthOf(extFont::DBCSToWchar(code, nextCode))));
                        i += 2;
                        continue;
                    }
                }
                // 无效双字节或尾部不完整，跳过首字节
                ++i;
            }
        }
    }

    /**
     * @brief 将文本按指定宽度拆分为多行
     *
     * 算法流程（按词为单位）：
     *   1. 跳过行首空白和换行符
     *   2. 用 forEachVisibleChar 确定下一个"词"的边界（内嵌图片按占位宽度计入词宽）
     *   3. 若当前行放不下该词，输出当前行
     *   4. 若词本身超宽，逐字符强制拆行（图片作为不可分割单元整体换行）
     *   5. 块级图片独占行：前后强制换行，并按切片高度保留额外占位行
     *   6. 将词追加到当前行
     *
     * 颜色状态在追加内容时增量维护，折行推送后 O(1) 继承到下一行。
     *
     * @param widthOf    字体测宽实现
     * @param imageWidth 图片占位宽度实现（见 forEachVisibleChar）
     * @param szText     输入文本（以 '\0' 结尾）
     * @param iBoxWidth  文本框像素宽度
     * @param lines      [out] 拆分结果（含颜色码/图片标签的原始行）
     */
    template<typename WidthOf, typename ImageWidth>
    void splitTextIntoLines(const WidthOf& widthOf, const ImageWidth& imageWidth, bool colorEnabled, const char* szText,
        const int iBoxWidth, std::vector<textLineStruct>& lines)
    {
        if (!*szText)
            return;

        // 缓存常用参数
        const int spaceWidth = widthOf(L' ');

        std::string lineBuf;
        int line_width = 0;

        // 当前行末尾的活跃颜色/对齐状态（随追加内容增量更新）
        std::string activeTag;
        bool highlightActive = false;
        int activeAlign = -1;
        bool lineHasVisible = false;

        // 推送当前行
        // inherit = true ：自动折行，颜色/对齐状态继承到下一行
        // inherit = false：显式换行符，状态重置
        auto pushLine = [&](bool inherit)
        {
            lines.push_back({ std::move(lineBuf), line_width });
            lineBuf.clear();
            line_width = 0;
            lineHasVisible = false;

            if (inherit)
            {
                // 对齐标签先注入、颜色标签后注入（避免 align 标签把继承的颜色重置为默认）
                if (activeAlign >= 0)
                {
                    const char* alignValue = nullptr;
                    std::size_t alignValueLen = 0;
                    const bool tagHasAlign = activeTag.size() >= 3
                        && findEmlAttr(activeTag.data() + 2, activeTag.size() - 2,
                            "align", 5, alignValue, alignValueLen);
                    if (!tagHasAlign)
                        appendAlignTag(lineBuf, activeAlign);
                }

                if (!activeTag.empty())
                    lineBuf += activeTag;
                else if (highlightActive)
                    lineBuf.push_back('{');
            }
            else
            {
                activeTag.clear();
                highlightActive = false;
                activeAlign = -1;
            }
        };

        // ============ 主循环：按词为单位处理 ============
        while (*szText)
        {
            // ---- 阶段 1：处理行首空白和换行符 ----
            int blankCount = 0;
            int blankWidth = 0;

            while (true)
            {
                uint8_t ch = static_cast<uint8_t>(*szText);
                if (ch == ' ')
                {
                    blankWidth += spaceWidth;
                    ++blankCount;
                    ++szText;
                }
                else if (ch == '\n')
                {
                    // 换行：当前行强制输出，重置状态
                    pushLine(false);
                    blankCount = 0;
                    blankWidth = 0;
                    ++szText;
                }
                else
                {
                    break;
                }
            }

            if (!*szText)
                break;

            // ---- 阶段 2：取词——使用 forEachVisibleChar 确定词边界 ----
            int wordWidth = 0;
            const char* wordStart = szText;
            bool blockBreak = false;                 // 词中出现块级图片：图片独占行
            const char* blockTagStart = nullptr;     // 块级图片标签起点（"{~"）
            int blockImageWidth = 0;
            int blockImageLines = 1;

            // realEnd 指向第一个 Space/Newline（触发停止处），或 '\0'
            const char* realEnd = forEachVisibleChar(widthOf, imageWidth, szText,
                [&](tokenType type, int width, int /*charBytes*/, const char* code, std::size_t codeLen)
                {
                    if (type == tokenType::SPACE || type == tokenType::NEWLINE)
                        return false;

                    if (type == tokenType::IMAGE)
                    {
                        imageTokenMetrics info;
                        if (imageWidth(code, codeLen, info) && info.isBlock)
                        {
                            // 块级图片：中断取词（图片前的片段作为独立词先处理）
                            blockBreak = true;
                            blockTagStart = code - 2; // 指向 "{~"
                            blockImageWidth = info.width;
                            blockImageLines = info.numLines;
                            return false;
                        }
                    }

                    wordWidth += width;
                    return true;
                });

            // ---- 块级图片：图片前片段 + 独占行 + 额外占位行 ----
            if (blockBreak)
            {
                // 图片前的词片段（若图片不在词首）
                const std::size_t prefixLen = static_cast<std::size_t>(blockTagStart - wordStart);
                if (prefixLen > 0)
                {
                    if (wordWidth > 0)
                    {
                        if (line_width + wordWidth + blankWidth > iBoxWidth)
                        {
                            if (line_width > 0)
                                pushLine(true);
                            blankCount = 0;
                            blankWidth = 0;
                        }

                        // 行首空格丢弃；词间空格保留并计入行宽
                        if (blankCount > 0 && (line_width > 0 || !lineBuf.empty()))
                        {
                            lineBuf.append(blankCount, ' ');
                            line_width += blankWidth;
                        }

                        lineBuf.append(wordStart, prefixLen);
                        line_width += wordWidth;
                        lineHasVisible = true;
                    }

                    // 纯标签前缀（wordWidth == 0）只更新状态，不生成空行
                    updateColorState(colorEnabled, wordStart, blockTagStart, activeTag, highlightActive, activeAlign);
                }

                // 图片独占行
                if (line_width > 0 || !lineBuf.empty())
                    pushLine(false);

                // 块级图片行继承当前对齐状态（ERA 中图片块同样带 HorizAlignment）
                if (activeAlign >= 0)
                    appendAlignTag(lineBuf, activeAlign);
                lineBuf.append(blockTagStart, static_cast<std::size_t>(realEnd - blockTagStart));
                line_width = blockImageWidth;
                pushLine(false);

                // 切片高度跨多个行高：为后续切片追加占位行（无锚点，仅推进行号）
                for (int extra = 1; extra < blockImageLines; ++extra)
                    pushLine(false);

                szText = realEnd;
                // 块级图片本身已结束该行；源码中紧跟的一个换行由图片消费，
                // 否则会额外生成一个空占位行（ERA 在图片后已插入换行）。
                if (*szText == '\n')
                    ++szText;
                continue;
            }

            // 没有可见字符（如纯颜色码后跟空格/结尾）：安全推进 szText
            if (wordWidth == 0)
            {
                // 保留标签字节：标签后若跟空格/换行导致本词宽度为 0，
                // 直接丢弃会让后续可见文本丢失颜色与对齐状态。
                if (realEnd > wordStart)
                    lineBuf.append(wordStart, static_cast<std::size_t>(realEnd - wordStart));

                // 仍需更新颜色状态，保证跨行继承正确
                updateColorState(colorEnabled, wordStart, realEnd, activeTag, highlightActive, activeAlign);
                szText = (realEnd > wordStart) ? realEnd : (wordStart + 1);
                continue;
            }

            // ---- 阶段 3：拆行判定 ----
            if (line_width + wordWidth + blankWidth > iBoxWidth)
            {
                // 超宽词（如无空格的中文长串）：从当前行剩余空间继续逐字符拆行，
                // 避免在词前整行断行导致上一行大量留白（如 "ERA" 独占一行）
                if (wordWidth > iBoxWidth)
                {
                    // 词前空格并入当前行
                    if (blankCount > 0 && (line_width > 0 || !lineBuf.empty()))
                    {
                        lineBuf.append(blankCount, ' ');
                        line_width += blankWidth;
                    }
                    blankCount = 0;
                    blankWidth = 0;

                    const char* p = wordStart;
                    while (p < realEnd)
                    {
                        const uint8_t code = static_cast<uint8_t>(*p);

                        // ---- 颜色标记/图片标签：保留到行缓冲；图片占位计入行宽 ----
                        if (code == '{' || code == '}')
                        {
                            const char* tagStart = p;
                            if (code == '{' && (p + 1 < realEnd) && *(p + 1) == '~')
                            {
                                p += 2; // 跳过 "{~"
                                while (p < realEnd && *p != '}')
                                    ++p;

                                const bool isImage = (p - tagStart > 2) && tagStart[2] == '>';
                                if (isImage)
                                {
                                    // 图片为不可分割单元：放不下先换行，再整体输出
                                    imageTokenMetrics info;
                                    const int imgW = imageWidth(tagStart + 2,
                                        static_cast<std::size_t>(p - tagStart - 2), info) ? info.width : 0;
                                    if (line_width + imgW > iBoxWidth && line_width > 0)
                                        pushLine(true);

                                    line_width += imgW;
                                    if (p < realEnd && *p == '}') // 跳过 '}'
                                        ++p;
                                    lineBuf.append(tagStart, p - tagStart);
                                    lineHasVisible = true;
                                    continue; // 图片不影响颜色状态
                                }

                                if (p < realEnd && *p == '}') // 跳过 '}'
                                    ++p;
                            }
                            else
                            {
                                // 单个 { 或 }
                                ++p;
                            }
                            lineBuf.append(tagStart, p - tagStart);
                            updateColorState(colorEnabled, tagStart, p, activeTag, highlightActive, activeAlign);
                            continue;
                        }

                        // ---- 可见字符：统一通过测宽入口获取宽度 ----
                        int charW = 0;
                        int charBytes = 0;
                        if (isSingleByte(code))
                        {
                            charW = widthOf(extFont::SingleByteToWchar(code));
                            charBytes = 1;
                        }
                        else
                        {
                            const uint8_t nextCode = (p + 1 < realEnd) ? static_cast<uint8_t>(*(p + 1)) : 0;
                            if (isDBCSLeadByte(code, nextCode))
                            {
                                charW = widthOf(extFont::DBCSToWchar(code, nextCode));
                                charBytes = 2;
                            }
                            else
                            {
                                charW = 0;
                                charBytes = 1;
                            }
                        }

                        if (line_width + charW > iBoxWidth && line_width > 0)
                            pushLine(true);

                        lineBuf.append(p, charBytes);
                        line_width += charW;
                        lineHasVisible = true;
                        p += charBytes;
                    }
                    szText = realEnd;
                    continue; // 词已处理完毕，跳过阶段 4
                }

                // 普通词：整体换行
                if (line_width > 0)
                    pushLine(true);
                blankCount = 0;
                blankWidth = 0;
            }

            // ---- 阶段 4：将词追加到当前行 ----
            // 行首空格丢弃；词间空格保留并计入行宽
            if (blankCount > 0 && (line_width > 0 || !lineBuf.empty()))
            {
                lineBuf.append(blankCount, ' ');
                line_width += blankWidth;
            }

            // 保留颜色标记原始字节（preprocessLine 将在渲染阶段剥离）
            lineBuf.append(wordStart, static_cast<std::size_t>(realEnd - wordStart));
            line_width += wordWidth;
            lineHasVisible = true;
            updateColorState(colorEnabled, wordStart, realEnd, activeTag, highlightActive, activeAlign);
            szText = realEnd;
        }

        // 输出最后一行
        if (lineHasVisible)
        {
            lines.push_back({ std::move(lineBuf), line_width });
        }
    }

    /** @brief 按实际布局算法折行后的行数与最大行宽 */
    struct wrappedLineMetrics
    {
        int count = 0;    ///< 折行后的行数（含块级图片的占位行）
        int maxWidth = 0; ///< 所有行中最大的行宽（像素）
    };

    /**
     * @brief 计算按实际布局算法折行后的行数与最大行宽
     *
     * 原版 font::LineLength / LongestWrappedLineWidth 与 fillLinesVector 使用
     * 同一套按词折行规则；测量 Hook 直接复用 splitTextIntoLines 的结果，
     * 保证对话框高度/宽度与实际绘制行一致（含超宽词、颜色标签与内嵌图片）。
     *
     * @param widthOf     单字符测宽实现
     * @param imageWidth  内嵌图片度量实现
     * @param colorEnabled 是否启用颜色标签（仅影响标签状态继承，不影响宽度）
     * @param szText       输入文本（以 '\0' 结尾）
     * @param iBoxWidth    文本框宽度（像素）
     * @return 行数与最大行宽；空文本返回 0/0
     */
    template<typename WidthOf, typename ImageWidth>
    wrappedLineMetrics measureWrappedLines(const WidthOf& widthOf, const ImageWidth& imageWidth,
        bool colorEnabled, const char* szText, const int iBoxWidth)
    {
        wrappedLineMetrics metrics;
        if (!szText || !*szText)
            return metrics;

        std::vector<textLineStruct> lines;
        splitTextIntoLines(widthOf, imageWidth, colorEnabled, szText, iBoxWidth, lines);
        metrics.count = static_cast<int>(lines.size());
        for (const textLineStruct& line : lines)
        {
            if (line.line_width > metrics.maxWidth)
                metrics.maxWidth = line.line_width;
        }
        return metrics;
    }
} // namespace H3FontExtension
