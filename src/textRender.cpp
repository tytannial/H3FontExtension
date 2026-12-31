//===----------------------------------------------------------------------===//
// 文本渲染：像素混合（16/32 位双路径）、字形绘制、DrawBoundedString Hook
//
// 布局与测量见 textLayout.cpp，插件入口见 H3FontExtension.cpp。
//===----------------------------------------------------------------------===//

#include "H3FontExtensionInternal.h"

#include "defImage.h"
#include "eraCompat.h"
#include "log.h"

#include <algorithm>
#include <cstring>

namespace H3FontExtension
{
    // ============================================================
    // Section 2: 像素混合（色深模板化）
    // ============================================================
    /**
     * @brief 精确除以 255（避免整数除法指令）
     *
     * 对 0 ≤ x ≤ 255×255 恒有 floor(x/255) == (x + (x>>8) + 1) >> 8。
     * 混合运算 fg*a + bg*(255-a) 是凸组合，最大值 255×255，在精确域内。
     */
    static inline uint8_t div255(uint32_t x)
    {
        return static_cast<uint8_t>((x + (x >> 8) + 1) >> 8);
    }

    /**
     * @brief 32 位 RGB888 的 alpha 混合（R/B 双通道并行）
     *
     * (fg & 0x00FF00FF) 把 B 放在低 16 位、R 放在高 16 位；两个通道各自与
     * alpha/inv 相乘后单通道乘积不超过 255×255，不会跨 16 位进位，因此一次
     * 32 位乘法即可同时处理 R 和 B。再对两个 16 位通道并行执行 (x+(x>>8)+1)>>8，
     * 与 div255 逐像素完全等价；G 通道单独计算。
     */
    static inline uint32_t blendRgb32(uint32_t fgColor, uint32_t bgColor, uint8_t alpha)
    {
        const uint32_t inv = 255u - alpha;
        const uint32_t product =
            (fgColor & 0x00FF00FFu) * alpha + (bgColor & 0x00FF00FFu) * inv;
        const uint32_t lanes = product + ((product >> 8) & 0x00FF00FFu) + 0x00010001u;
        const uint32_t rb = (lanes >> 8) & 0x00FF00FFu;

        uint32_t g = ((fgColor >> 8) & 0xFFu) * alpha + ((bgColor >> 8) & 0xFFu) * inv;
        g = (g + (g >> 8) + 1u) >> 8;
        return rb | (g << 8);
    }

    /**
     * @brief 16 位 RGB565 的 alpha 混合（R/B 双通道并行）
     *
     * 先把 5/6/5 位通道展开为与原实现一致的 8 位值（<<3 / <<2 / <<3），
     * 再复用与 32 位路径相同的 16 位双通道 div255 计算，最后压回 RGB565。
     */
    static inline uint16_t blendRgb16(uint16_t fgColor, uint16_t bgColor, uint8_t alpha)
    {
        const uint32_t inv = 255u - alpha;
        const uint32_t fgR = ((fgColor >> 11) & 0x1F) << 3;
        const uint32_t fgG = ((fgColor >> 5) & 0x3F) << 2;
        const uint32_t fgB = (fgColor & 0x1F) << 3;
        const uint32_t bgR = ((bgColor >> 11) & 0x1F) << 3;
        const uint32_t bgG = ((bgColor >> 5) & 0x3F) << 2;
        const uint32_t bgB = (bgColor & 0x1F) << 3;

        const uint32_t product =
            ((fgR << 16) | fgB) * alpha + ((bgR << 16) | bgB) * inv;
        const uint32_t lanes = product + ((product >> 8) & 0x00FF00FFu) + 0x00010001u;
        const uint32_t rb = (lanes >> 8) & 0x00FF00FFu;

        uint32_t g = fgG * alpha + bgG * inv;
        g = (g + (g >> 8) + 1u) >> 8;
        const uint32_t r = (rb >> 16) & 0xFFu;
        const uint32_t b = rb & 0xFFu;
        return static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
    }

    /** @brief alpha 混合前景色（Is32=true: RGB888，false: RGB565） */
    template<bool Is32>
    static inline void blendPixel(uint8_t* rowBuf, int col, uint32_t fgColor, uint8_t alpha)
    {
        // 快速路径：完全不透明像素直接写入（非抗锯齿字形的绝大多数像素）
        if (alpha == 255)
        {
            if constexpr (Is32)
                *(reinterpret_cast<uint32_t*>(rowBuf) + col) = fgColor;
            else
                *(reinterpret_cast<uint16_t*>(rowBuf) + col) = static_cast<uint16_t>(fgColor);
            return;
        }

        if constexpr (Is32)
        {
            uint32_t* dst = reinterpret_cast<uint32_t*>(rowBuf) + col;
            *dst = blendRgb32(fgColor, *dst, alpha);
        }
        else
        {
            uint16_t* dst = reinterpret_cast<uint16_t*>(rowBuf) + col;
            *dst = blendRgb16(static_cast<uint16_t>(fgColor), *dst, alpha);
        }
    }

    /** @brief alpha 混合阴影色（Is32=true: RGB888 混合，false: 直写保持原风格） */
    template<bool Is32>
    static inline void blendShadow(uint8_t* rowBuf, int col, uint32_t shadowColor, uint8_t alpha)
    {
        if constexpr (Is32)
        {
            // 快速路径：完全不透明像素直接写入
            if (alpha == 255)
            {
                *(reinterpret_cast<uint32_t*>(rowBuf) + col) = shadowColor;
                return;
            }

            uint32_t* dst = reinterpret_cast<uint32_t*>(rowBuf) + col;
            *dst = blendRgb32(shadowColor, *dst, alpha);
        }
        else
        {
            // 16 位色深：完全不透明时直接写入（保持原风格）；
            // EML 半透明文本需要按 alpha 混合
            if (alpha == 255)
            {
                *(reinterpret_cast<uint16_t*>(rowBuf) + col) = static_cast<uint16_t>(shadowColor);
                return;
            }

            uint16_t* dst = reinterpret_cast<uint16_t*>(rowBuf) + col;
            *dst = blendRgb16(static_cast<uint16_t>(shadowColor), *dst, alpha);
        }
    }

    /** @brief 合并字形覆盖度与文本透明度（各自 0..255） */
    static inline uint8_t scaleAlpha(uint8_t glyphAlpha, uint8_t textAlpha)
    {
        if (textAlpha == 255)
            return glyphAlpha;
        return static_cast<uint8_t>((static_cast<uint32_t>(glyphAlpha) * textAlpha + 127u) / 255u);
    }

    /** @brief 直接写入像素（无混合，用于原版位图字体的硬边缘像素） */
    template<bool Is32>
    static inline void writePixel(uint8_t* rowBuf, int col, uint32_t color)
    {
        if constexpr (Is32)
            *(reinterpret_cast<uint32_t*>(rowBuf) + col) = color;
        else
            *(reinterpret_cast<uint16_t*>(rowBuf) + col) = static_cast<uint16_t>(color);
    }
    // ============================================================
    // Section 5: 字符 & 文本渲染
    // ============================================================

    /** @brief 位图行起始指针（对应旧 H3LoadedPcx16::GetRow，调用方负责边界检查） */
    static inline uint8_t* getPcxRow(Bitmap16Bit* pcx, int row)
    {
        return reinterpret_cast<uint8_t*>(pcx->map) + static_cast<std::size_t>(row) * pcx->Pitch;
    }

    /**
     * @brief 使用游戏原版 .fnt 位图绘制单个 ASCII 字符
     *
     * 逐像素读取字形数据：0 = 透明跳过，255 = 前景色，其余 = 阴影色
     * （原版字体的阴影/描边信息直接烘焙在位图中），硬边直写不做混合。
     * 按目标 PCX 边界裁剪，杜绝越界写入。
     *
     * @tparam Is32      是否 32 位色深
     * @param pFont      字体指针
     * @param pOutputPcx 目标 PCX 图像缓冲区
     * @param ch         待绘制字符（0x20-0x7E）
     * @param iX         绘制起点 X 坐标（字身左边缘，不含左边距）
     * @param iY         绘制起点 Y 坐标（字形顶部）
     * @param uFontColor 前景色（已转换为当前色深格式）
     * @return 是否实际绘制了像素
     */
    template<bool Is32>
    static bool drawCharBitmap(fontExt* pFont, Bitmap16Bit* pOutputPcx, wchar_t ch,
        int iX, int iY, uint32_t uFontColor, uint32_t shadowColor, uint8_t textAlpha)
    {
        const auto& spacing = pFont->fr.abc[static_cast<uint8_t>(ch)];
        const int span = spacing.abcB;
        const int rows = pFont->ori_height;
        const int startX = iX + spacing.abcA;
        if (span <= 0 || rows <= 0 || !pFont->Data)
            return false;

        // 字形偏移与尺寸越界保护（防御损坏/异常的字体数据）
        const uint32_t glyphOffset = pFont->fr.Offset[static_cast<uint8_t>(ch)];
        if (glyphOffset >= pFont->DataSize ||
            glyphOffset + static_cast<size_t>(span) * rows > pFont->DataSize)
            return false;

        const uint8_t* fontBuf = pFont->Data + glyphOffset;

        const int pcxW = pOutputPcx->Width;
        const int pcxH = pOutputPcx->Height;

        int colStart = 0, colEnd = span;
        if (startX < 0)
            colStart = -startX;
        if (startX + colEnd > pcxW)
            colEnd = pcxW - startX;
        if (colStart >= colEnd)
            return false;

        int rowStart = 0, rowEnd = rows;
        if (iY < 0)
            rowStart = -iY;
        if (iY + rowEnd > pcxH)
            rowEnd = pcxH - iY;
        if (rowStart >= rowEnd)
            return false;

        uint8_t* rowBuf = getPcxRow(pOutputPcx, iY + rowStart);
        const uint8_t* srcRow = fontBuf + static_cast<size_t>(rowStart) * span;

        for (int rowIdx = rowStart; rowIdx < rowEnd; ++rowIdx)
        {
            for (int colIdx = colStart; colIdx < colEnd; ++colIdx)
            {
                const uint8_t pixel = srcRow[colIdx];
                if (!pixel)
                    continue;

                // 255 为正常前景，其余非零值为原版位图自带的阴影/过渡色（调色板索引 32）
                if (pixel == 0xFF)
                {
                    if (textAlpha == 255)
                        writePixel<Is32>(rowBuf, startX + colIdx, uFontColor);
                    else
                        blendPixel<Is32>(rowBuf, startX + colIdx, uFontColor, textAlpha);
                }
                else
                {
                    // ERA DrawCharacterToPcx：非 255 的字形象素是阴影覆盖度，
                    // 其 alpha 由字形像素与文本透明度共同决定
                    const uint8_t shadowAlpha = (textAlpha == 255)
                        ? 255
                        : static_cast<uint8_t>(0xFFu
                            - ((((256 - pixel) * (255 - textAlpha)) & 0xFF00u) >> 8));
                    if (shadowAlpha == 255)
                        writePixel<Is32>(rowBuf, startX + colIdx, shadowColor);
                    else
                        blendShadow<Is32>(rowBuf, startX + colIdx, shadowColor, shadowAlpha);
                }
            }

            rowBuf += pOutputPcx->Pitch;
            srcRow += span;
        }

        return true;
    }

    /**
     * @brief 绘制单个字符到 PCX 缓冲区（系统字体渲染 / 原版 ASCII 位图双路径）
     *
     * GBK 汉字一律通过系统字体后端（DirectWrite，不可用时 GDI）实时渲染 + alpha 混合；
     * ASCII 字符按字体的 OriginalAscii 开关决定：开启时走原版 .fnt 位图，
     * 关闭时同样走系统字体后端。
     * 两条路径均按目标 PCX 边界裁剪，杜绝越界写入。
     *
     * @tparam Is32      是否 32 位色深
     * @param pFont      字体指针
     * @param pOutputPcx 目标 PCX 图像缓冲区
     * @param wch        待绘制字符（wchar_t）
     * @param iX         绘制起点 X 坐标
     * @param iY         绘制起点 Y 坐标
     * @param uFontColor 前景色（已转换为当前色深格式）
     * @return 是否实际绘制了像素
     */
    /**
     * @brief 将已解析的 alpha/阴影掩膜绘制到目标位图
     */
    template<bool Is32>
    static bool drawGlyphAlpha(fontExt* pFont, Bitmap16Bit* pOutputPcx,
        const uint8_t* glyph, const uint8_t* shadowData,
        int iX, int iY, uint32_t uFontColor, uint32_t shadowColor, uint8_t textAlpha)
    {
        auto cFont = pFont->ext_data;
        const int glyphW = cFont->glyph_width;
        const int pcxW = pOutputPcx->Width;
        const int pcxH = pOutputPcx->Height;

        // 读取字形池中的 alpha 包围盒头，跳过字形四周的透明空白
        uint32_t boundsLo = 0;
        uint32_t boundsHi = 0;
        std::memcpy(&boundsLo, glyph - extFont::GlyphHeaderBytes, sizeof(boundsLo));
        std::memcpy(&boundsHi, glyph - 4, sizeof(boundsHi));
        if (boundsHi == extFont::GlyphBoundsEmpty)
            return false; // 空白字形（如空格）

        // ---- 按字形包围盒 + 目标位图边界裁剪（GetRow 无边界检查，越界会破坏内存）----
        int colStart = static_cast<int>(boundsLo & 0xFFFFu);
        int rowStart = static_cast<int>((boundsLo >> 16) & 0xFFFFu);
        int colEnd = static_cast<int>(boundsHi & 0xFFFFu) + 1;
        int rowEnd = static_cast<int>((boundsHi >> 16) & 0xFFFFu) + 1;
        if (iX < 0)
            colStart = std::max(colStart, -iX);
        if (iX + colEnd > pcxW)
            colEnd = pcxW - iX;
        if (colStart >= colEnd)
            return false;

        if (iY < 0)
            rowStart = std::max(rowStart, -iY);
        if (iY + rowEnd > pcxH)
            rowEnd = pcxH - iY;
        if (rowStart >= rowEnd)
            return false;

        const bool drawShadow = cFont->draw_shadow;

        uint8_t* rowBuf = getPcxRow(pOutputPcx, iY + rowStart);
        const uint8_t* glyphRow = glyph + static_cast<size_t>(rowStart) * glyphW;

        // 预合成阴影掩膜（字形内部重叠位置已抑制，渲染期无需再读相邻像素）
        const uint8_t* shadowRow = (drawShadow && shadowData)
            ? shadowData + static_cast<size_t>(rowStart) * glyphW : nullptr;

        for (int rowIdx = rowStart; rowIdx < rowEnd; ++rowIdx)
        {
            // 阴影行（下移 1 像素），越界则不绘制
            uint8_t* shadowRowBuf = nullptr;
            if (shadowRow && iY + rowIdx + 1 < pcxH)
                shadowRowBuf = getPcxRow(pOutputPcx, iY + rowIdx + 1);

            for (int colIdx = colStart; colIdx < colEnd; ++colIdx)
            {
                const uint8_t alpha = scaleAlpha(glyphRow[colIdx], textAlpha);
                if (alpha == 0)
                    continue;

                const int px = iX + colIdx;

                // Alpha 混合前景色（读 bg → 混合 fgColor → 写入）
                blendPixel<Is32>(rowBuf, px, uFontColor, alpha);

                // Alpha 混合阴影（右下偏移 1 像素）
                if (shadowRowBuf && px + 1 < pcxW && shadowRow[colIdx])
                    blendShadow<Is32>(shadowRowBuf, px + 1, shadowColor,
                        scaleAlpha(shadowRow[colIdx], textAlpha));
            }

            rowBuf += pOutputPcx->Pitch;
            glyphRow += glyphW;
            if (shadowRow)
                shadowRow += glyphW;
        }

        return true;
    }

    template<bool Is32>
    static bool drawChar(fontExt* pFont, Bitmap16Bit* pOutputPcx, wchar_t wch,
        int iX, int iY, uint32_t uFontColor, uint32_t shadowColor, uint8_t textAlpha = 255)
    {
        auto cFont = pFont->ext_data;

        // 原版 ASCII 位图路径（字体缓冲区缺失时回退系统字体后端）
        if (cFont->UsesOriginalAscii(wch) && pFont->Data)
            return drawCharBitmap<Is32>(pFont, pOutputPcx, wch, iX, iY, uFontColor, shadowColor, textAlpha);

        // 非当前代码页字符 → 跳过（避免系统字体渲染为方块）
        if (!extFont::IsEncodableChar(wch))
            return false;

        const uint8_t* glyph = cFont->GetGlyphAlpha(wch);
        if (!glyph)
            return false;

        const uint8_t* shadow = cFont->draw_shadow ? cFont->GetGlyphShadow(wch) : nullptr;
        return drawGlyphAlpha<Is32>(pFont, pOutputPcx, glyph, shadow,
            iX, iY, uFontColor, shadowColor, textAlpha);
    }

    /**
     * @brief 绘制布局阶段已解析好掩膜指针的字符（绘制热路径）
     *
     * glyph 来自 cleanLine.glyphs：nullptr 表示原版 .fnt 位图 ASCII 或无可用字形。
     * 系统字体的阴影掩膜位于 alpha 相邻块（布局阶段已预热并保证已生成），
     * 这里直接按 glyphBytes 偏移取用，不再查字形缓存/可编码表。
     */
    template<bool Is32>
    static bool drawResolvedChar(fontExt* pFont, Bitmap16Bit* pOutputPcx, wchar_t wch,
        const uint8_t* glyph, int iX, int iY, uint32_t uFontColor, uint32_t shadowColor,
        uint8_t textAlpha = 255)
    {
        auto cFont = pFont->ext_data;

        if (cFont->UsesOriginalAscii(wch) && pFont->Data)
            return drawCharBitmap<Is32>(pFont, pOutputPcx, wch, iX, iY, uFontColor, shadowColor, textAlpha);
        if (!glyph)
            return false;

        const std::size_t glyphBytes =
            static_cast<std::size_t>(cFont->glyph_width) * cFont->EffectiveHeight();
        const uint8_t* shadow = cFont->draw_shadow ? glyph + glyphBytes : nullptr;
        return drawGlyphAlpha<Is32>(pFont, pOutputPcx, glyph, shadow,
            iX, iY, uFontColor, shadowColor, textAlpha);
    }

    /** @brief 优先使用布局缓存中的字形掩膜，缺失时回退到通用绘制入口 */
    template<bool Is32>
    static void drawLineChar(fontExt* pFont, Bitmap16Bit* pOutputPcx, const cleanLine& line, int charIdx,
        wchar_t wch, int iX, int iY, uint32_t uFontColor, uint32_t shadowColor, uint8_t textAlpha)
    {
        if (charIdx >= 0 && static_cast<std::size_t>(charIdx) < line.glyphs.size())
        {
            drawResolvedChar<Is32>(pFont, pOutputPcx, wch, line.glyphs[static_cast<std::size_t>(charIdx)],
                iX, iY, uFontColor, shadowColor, textAlpha);
        }
        else
        {
            drawChar<Is32>(pFont, pOutputPcx, wch, iX, iY, uFontColor, shadowColor, textAlpha);
        }
    }

    /**
     * @brief 绘制一个内嵌 DEF 图片锚点（行内完整帧 / 块级逐行切片）
     *
     * 行内图片：完整帧 + valign 垂直对齐；
     * 块级图片：按字体行高逐行切片绘制（与 ERA 行重建公式一致），
     * 超出行数或文本框底部的切片停止绘制。
     * 16/32 位像素格式由游戏绘制函数（0x47B610）的适配层处理，此处不区分色深。
     *
     * @param img        图片锚点（sprite/帧/切片/镜像）
     * @param pcx        目标 PCX
     * @param x          锚点的水平位置（占位框左边缘）
     * @param lineY      首行顶部 Y
     * @param fontHeight 行高
     * @param bottomBound 文本框底部 Y（超出不再绘制）
     */
    static void drawImageAnchor(const imageAnchor& img, Bitmap16Bit* pcx,
        int x, int lineY, int fontHeight, int bottomBound)
    {
        if (!img.sprite || img.sliceHeight <= 0)
            return;

        if (img.numLines <= 1)
        {
            // 行内图片：完整帧 + valign 行内对齐
            int y;
            switch (img.valign)
            {
            case imageVAlign::Top:
                y = lineY;
                break;
            case imageVAlign::Bottom:
                y = lineY + fontHeight - img.sliceHeight;
                break;
            case imageVAlign::Middle:
            default:
                y = lineY + (fontHeight - img.sliceHeight) / 2;
                break;
            }
            y += img.offsetY;

            if (y < bottomBound)
            {
                drawSpriteFrame(img.sprite, img.group, img.frame,
                    0, img.sliceStartY, 0, img.sliceHeight,
                    pcx, x + img.offsetX, y, img.mirror);
            }
            return;
        }

        // 块级图片：按行高逐行切片
        for (int n = 0; n < img.numLines; ++n)
        {
            int srcY;
            int srcH;
            int dstOffY;
            if (n == 0)
            {
                srcY = img.sliceStartY;
                srcH = std::min(img.sliceHeight, fontHeight - img.offsetY);
                dstOffY = img.offsetY;
            }
            else
            {
                srcY = n * fontHeight - img.offsetY;
                srcH = std::min(img.sliceHeight - srcY, fontHeight);
                dstOffY = 0;
            }

            if (srcH <= 0)
                break;

            const int y = lineY + n * fontHeight + dstOffY;
            if (y >= bottomBound)
                break;

            drawSpriteFrame(img.sprite, img.group, img.frame,
                0, srcY, 0, srcH,
                pcx, x + img.offsetX, y, img.mirror);
        }
    }

    /** @brief 读取 clean text 中 pos 处的可见字符，并返回下一个字符的字节偏移 */
    static wchar_t decodeVisibleChar(const std::string& text, std::size_t pos, std::size_t& next)
    {
        const uint8_t code = static_cast<uint8_t>(text[pos]);
        if (isSingleByte(code))
        {
            next = pos + 1;
            return extFont::SingleByteToWchar(code);
        }
        if (pos + 1 < text.size()
            && isDBCSLeadByte(code, static_cast<uint8_t>(text[pos + 1])))
        {
            next = pos + 2;
            return extFont::DBCSToWchar(code, static_cast<uint8_t>(text[pos + 1]));
        }
        next = pos + 1;
        return extFont::SingleByteToWchar(code);
    }

    /**
     * @brief 逐行绘制预处理后的文本（含颜色切换与水平对齐）
     *
     * @tparam Is32       是否 32 位色深
     * @param pFont       字体指针
     * @param pPcx        目标 PCX 图像缓冲区
     * @param textLines   预处理后的文本行
     * @param iX/iY       文本框左上角坐标
     * @param startY      垂直对齐偏移
     * @param iBoxWidth   文本框宽度
     * @param iBoxHeight  文本框高度
     * @param uAlignFlags 水平对齐标志（VCENTER/VBOTTOM 位已清除）
     * @param default_color 默认渲染颜色
     * @param shift       字形在行高内的垂直居中偏移
     * @param fontHeight  行高
     * @param cursorPos   输入光标位置（原始文本字节索引，-1 = 无光标；每行从 0 起算）
     */
    template<bool Is32>
    static void drawLines(fontExt* pFont, Bitmap16Bit* pPcx, const std::vector<cleanLine>& textLines,
        int iX, int iY, int startY, int iBoxWidth, int iBoxHeight, uint32_t uAlignFlags,
        uint32_t default_color, uint32_t shadowColor, int shift, int fontHeight, int cursorPos)
    {
        auto* extFont = pFont->ext_data;
        const int lineCount = static_cast<int>(textLines.size());
        const int bottomBound = iY + iBoxHeight;
        const int rightBound = iX + iBoxWidth;
        const int nbsp = nbspWidth(*pFont);
        // 原版位图 ASCII 位置：行内居中 + 原版基线偏移（对应原版 DrawStringExecute 的 y + fr.baseyoffset）
        const int asciiShift = (fontHeight - pFont->ori_height) / 2 + pFont->fr.baseyoffset;

        for (int rowIdx = 0; rowIdx < lineCount; ++rowIdx)
        {
            const cleanLine& line = textLines[rowIdx];
            if (line.line_width == 0)
                continue;

            // 行超出文本框底部时停止（与原版 DrawBoundedString 的 currY == 0 首行例外一致）
            const int lineRelY = startY + rowIdx * fontHeight;
            if (lineRelY != 0 && lineRelY + fontHeight > iBoxHeight)
                break;

            // 原版 DrawBoundedString 的行宽会补上首字符负 abcA、末字符负 abcC 的外伸部分；
            // 水平对齐使用补正后的宽度，绘制起点再按首字符负 abcA 回移，使墨迹与行起点对齐
            int displayWidth = line.line_width;
            int firstPenShift = 0;
            const bool startsWithImage = !line.images.empty() && line.images.front().bytePos == 0;
            const bool endsWithImage = !line.images.empty() && line.images.back().bytePos == line.text.size();
            if (!line.text.empty())
            {
                if (!startsWithImage)
                {
                    std::size_t next = 0;
                    const wchar_t first = decodeVisibleChar(line.text, 0, next);
                    if (extFont->UsesOriginalAscii(first) && pFont->Data)
                    {
                        const int a = pFont->fr.abc[static_cast<uint8_t>(first)].abcA;
                        if (a < 0)
                        {
                            displayWidth -= a;
                            firstPenShift = -a;
                        }
                    }
                }
                if (!endsWithImage)
                {
                    std::size_t lastStart = line.text.size() - 1;
                    if (lastStart > 0)
                    {
                        const uint8_t c = static_cast<uint8_t>(line.text[lastStart]);
                        if (!isSingleByte(c)
                            && isDBCSLeadByte(static_cast<uint8_t>(line.text[lastStart - 1]), c))
                            --lastStart;
                    }
                    std::size_t next = 0;
                    const wchar_t last = decodeVisibleChar(line.text, lastStart, next);
                    if (extFont->UsesOriginalAscii(last) && pFont->Data)
                    {
                        const int cc = pFont->fr.abc[static_cast<uint8_t>(last)].abcC;
                        if (cc < 0)
                            displayWidth -= cc;
                    }
                }
            }

            // 水平对齐：文本内 align 标签（ERA EML）优先于游戏传入的对齐参数
            const uint32_t lineAlign = (line.align >= 0)
                ? static_cast<uint32_t>(line.align) : uAlignFlags;
            int startX = 0;
            switch (lineAlign)
            {
            case font::CENTER_JUSTIFIED: startX = (iBoxWidth - displayWidth) / 2; break; // 居中
            case font::RIGHT_JUSTIFIED:  startX = iBoxWidth - displayWidth;        break; // 右对齐
            }

            int curX = iX + startX + firstPenShift;
            const char* const textData = line.text.data();
            const char* p = textData;
            const char* const end = p + line.text.size();

            // 颜色跟踪
            uint32_t curColor = default_color;
            uint8_t curAlpha = 255;
            std::size_t stopIdx = 0;
            const std::size_t stopCount = line.stops.size();

            // 图片锚点跟踪（按 bytePos 升序）
            std::size_t imageIdx = 0;
            const std::size_t imageCount = line.images.size();

            const int lineY = iY + startY + rowIdx * fontHeight;
            const int asciiLineY = lineY + asciiShift; // 原版位图 ASCII 行位置
            const int gdiLineY = lineY + shift;        // 系统字体字形行内居中位置

            // 原版位图 ASCII 与系统字体字形的垂直偏移不同，绘制时按字符类型选择
            auto glyphY = [&](wchar_t wch) -> int
            {
                return extFont->UsesOriginalAscii(wch) ? asciiLineY : gdiLineY;
            };

            // 文本框垂直边界：字形整体在框外时不绘制（对应原版 DrawStringExecute 的
            // y < clipY / y + height > clipY + clipHeight 两个判断）
            auto fitsVertically = [&](wchar_t wch, int top) -> bool
            {
                const bool originalAscii = extFont->UsesOriginalAscii(wch) && pFont->Data;
                const int glyphHeight = originalAscii ? pFont->ori_height : extFont->EffectiveHeight();
                return top >= iY && top + glyphHeight <= bottomBound;
            };

            // 文本左边界：原版会跳过 x + abcA < clipX 的前导字符；
            // 系统字体没有 .fnt bearing，按左边缘 0 处理
            auto fitsHorizontallyFromLeft = [&](wchar_t wch, int x) -> bool
            {
                int bearing = 0;
                if (extFont->UsesOriginalAscii(wch) && pFont->Data)
                    bearing = pFont->fr.abc[static_cast<uint8_t>(wch)].abcA;
                return x + bearing >= iX;
            };

            // 可见字符序号仅用于索引 advances；光标位置按原始字节计数
            int charIdx = 0;
            bool clippedAtRight = false;

            while (p < end)
            {
                // 检查当前位置是否有颜色变更
                const std::size_t byte_pos = static_cast<std::size_t>(p - textData);
                while (stopIdx < stopCount && line.stops[stopIdx].byte_pos == byte_pos)
                {
                    curColor = line.stops[stopIdx].color;
                    curAlpha = line.stops[stopIdx].alpha;
                    ++stopIdx;
                }

                // 在当前位置绘制内嵌图片锚点并推进占位宽度
                while (imageIdx < imageCount && line.images[imageIdx].bytePos == byte_pos)
                {
                    const imageAnchor& img = line.images[imageIdx];
                    // 原版以 NBSP 占位字符做右边界判断：首个占位字符放不下就停止本行
                    if (curX + nbsp > rightBound)
                    {
                        clippedAtRight = true;
                        break;
                    }
                    drawImageAnchor(img, pPcx, curX, lineY, fontHeight, bottomBound);
                    curX += img.width;
                    ++imageIdx;
                    // 图片以一串 NBSP 占位：占位总宽越过右边界时，原版会在后续
                    // 占位字符处 break，行尾光标/后续图片不再绘制
                    if (curX > rightBound)
                    {
                        clippedAtRight = true;
                        break;
                    }
                }
                if (clippedAtRight)
                    break;

                const uint8_t code = static_cast<uint8_t>(*p);
                // 原版 DrawStringExecute 的 cursorPos/colora 按输入字节计数
                // （中文 SoD 对双字节字符一次 +2）；必须比较字节偏移而非可见字符序号，
                // 否则 DBCS 字符前的光标会提前出现。
                const int cursorBytePos = static_cast<int>(byte_pos);

                if (isSingleByte(code))
                {
                    const wchar_t wch = extFont::SingleByteToWchar(code);
                    const int advance = line.advances[charIdx];
                    if (curX + advance > rightBound)
                    {
                        clippedAtRight = true;
                        break;
                    }
                    const int y = glyphY(wch);
                    if (fitsVertically(wch, y) && fitsHorizontallyFromLeft(wch, curX))
                        drawLineChar<Is32>(pFont, pPcx, line, charIdx, wch,
                            curX, y, curColor, shadowColor, curAlpha);
                    if (cursorPos == cursorBytePos
                        && fitsVertically(L'_', glyphY(L'_')))
                        drawChar<Is32>(pFont, pPcx, L'_', curX, glyphY(L'_'), default_color, shadowColor);
                    curX += advance; // 布局阶段预计算，绘制期零测量
                    ++p;
                    ++charIdx;
                }
                else
                {
                    uint8_t nextCode = (end - p >= 2) ? static_cast<uint8_t>(p[1]) : 0;
                    if (isDBCSLeadByte(code, nextCode))
                    {
                        const wchar_t wch = extFont::DBCSToWchar(code, nextCode);
                        const int advance = line.advances[charIdx];
                        if (curX + advance > rightBound)
                        {
                            clippedAtRight = true;
                            break;
                        }
                        const int y = glyphY(wch);
                        if (fitsVertically(wch, y) && fitsHorizontallyFromLeft(wch, curX))
                            drawLineChar<Is32>(pFont, pPcx, line, charIdx, wch,
                                curX, y, curColor, shadowColor, curAlpha);
                        if (cursorPos == cursorBytePos
                            && fitsVertically(L'_', glyphY(L'_')))
                            drawChar<Is32>(pFont, pPcx, L'_', curX, glyphY(L'_'), default_color, shadowColor);
                        curX += advance; // 布局阶段预计算，绘制期零测量
                        p += 2;
                        ++charIdx;
                    }
                    else
                    {
                        // 无效双字节，当单字节处理
                        const wchar_t wch = extFont::SingleByteToWchar(code);
                        const int advance = line.advances[charIdx];
                        if (curX + advance > rightBound)
                        {
                            clippedAtRight = true;
                            break;
                        }
                        const int y = glyphY(wch);
                        if (fitsVertically(wch, y) && fitsHorizontallyFromLeft(wch, curX))
                            drawLineChar<Is32>(pFont, pPcx, line, charIdx, wch,
                                curX, y, curColor, shadowColor, curAlpha);
                        if (cursorPos == cursorBytePos
                            && fitsVertically(L'_', glyphY(L'_')))
                            drawChar<Is32>(pFont, pPcx, L'_', curX, glyphY(L'_'), default_color, shadowColor);
                        curX += advance; // 布局阶段预计算，绘制期零测量
                        ++p;
                        ++charIdx;
                    }
                }
            }

            // 原版遇到右边界会 break 出整行绘制（含行尾光标/图片）；
            // 继续尝试绘制只会把被裁剪内容画到框外
            if (clippedAtRight)
                continue;

            // 行尾图片锚点（bytePos == clean text 长度）
            while (imageIdx < imageCount)
            {
                const imageAnchor& img = line.images[imageIdx];
                if (curX + nbsp > rightBound)
                {
                    clippedAtRight = true;
                    break;
                }
                drawImageAnchor(img, pPcx, curX, lineY, fontHeight, bottomBound);
                curX += img.width;
                ++imageIdx;
                if (curX > rightBound)
                {
                    clippedAtRight = true;
                    break;
                }
            }
            if (clippedAtRight)
                continue;

            // 行尾光标（cursorPos 等于本行可见字符数）
            if (cursorPos != -1 && cursorPos == static_cast<int>(line.text.size())
                && fitsVertically(L'_', glyphY(L'_')))
                drawChar<Is32>(pFont, pPcx, L'_', curX, glyphY(L'_'), curColor, shadowColor, curAlpha);
        }
    }

    /**
     * @brief DebugLog 开启时的绘制耗时统计（每次 DrawText 计时，约每秒输出一次汇总）
     *
     * 默认关闭时构造/析构只各做一次布尔判断，不读计时器、不写日志；
     * 用于给后续热路径优化提供数据，而不是凭感觉调优。
     */
    struct drawProfileScope
    {
        LARGE_INTEGER start = {};
        bool active = false;

        drawProfileScope()
        {
            active = gDebugLog;
            if (active)
                ::QueryPerformanceCounter(&start);
        }

        ~drawProfileScope()
        {
            if (!active)
                return;

            LARGE_INTEGER end = {};
            ::QueryPerformanceCounter(&end);
            static LARGE_INTEGER frequency = {};
            if (frequency.QuadPart == 0)
                ::QueryPerformanceFrequency(&frequency);

            static double accumulatedMs = 0.0;
            static unsigned int calls = 0;
            static DWORD lastFlush = ::GetTickCount();

            if (frequency.QuadPart > 0)
            {
                accumulatedMs += static_cast<double>(end.QuadPart - start.QuadPart)
                    * 1000.0 / static_cast<double>(frequency.QuadPart);
            }
            ++calls;
            const DWORD now = ::GetTickCount();
            if (now - lastFlush >= 1000)
            {
                logInfo("绘制耗时统计：%u 次/秒，平均 %.3f ms/次，合计 %.3f ms/秒",
                    calls, accumulatedMs / calls, accumulatedMs);
                accumulatedMs = 0.0;
                calls = 0;
                lastFlush = now;
            }
        }
    };

    /**
     * @brief 在指定矩形区域内绘制多行文本
     *
     * 完整渲染管线：
     *   1. getOrCreateLayout → 拆行 + 颜色解析（布局缓存命中时零开销）
     *   2. 计算垂直对齐偏移
     *   3. 按色深模板化逐行逐字符绘制（含颜色切换）
     *
     * @param pFont       字体指针
     * @param szText      输入文本（含颜色码和控制字符）
     * @param pPcx        目标 PCX 图像缓冲区
     * @param iX          文本框左上角 X 坐标
     * @param iY          文本框左上角 Y 坐标
     * @param iBoxWidth   文本框像素宽度
     * @param iBoxHeight  文本框像素高度
     * @param uColorIdx   颜色索引（游戏调色板索引）
     * @param uAlignFlags 对齐标志（font::EJustify 位掩码）
     * @param iFontStyle  输入光标位置（原始文本字节索引，-1 = 无光标）
     */
    void __fastcall H3Font_DrawText(fontExt* pFont, void* /*edx*/, const char* szText, Bitmap16Bit* pPcx,
        int iX, int iY, int iBoxWidth, int iBoxHeight,
        uint32_t uColorIdx, uint32_t uAlignFlags, int iFontStyle)
    {
        drawProfileScope profile;
        if (!szText || iBoxWidth == 0 || !pPcx || !pFont->ext_data)
            return;

        // ERA 共存适配：首绘时安装测量 Hook、恢复动态宽度并检测覆盖（原版为空操作）
        if (gEraCompatPending)
            ensureEraCompatibility();

        // 绘制前重新判定色深：此时 HD Mod 已完全初始化，判定最可靠，
        // 且能感知运行中的色深切换
        updateBitMode();

        // ========== 阶段一：解析颜色与字体度量 ==========
        const uint32_t ci = fontColorIndex(uColorIdx);
        const uint32_t default_color = gGetColor(pFont->p16, ci);
        const uint32_t highlight_color = gGetColor(pFont->p16, ci + 1);
        const uint32_t shadowColor = gGetColor(pFont->p16, ShadowColorIndex);
        const bool is32bit = gBitMode != 0;

        auto* extFont = pFont->ext_data;
        const int fontHeight = pFont->fr.height;
        const int effHeight = extFont->EffectiveHeight(); // 含底部边距的有效字形高度

        // 统一垂直偏移：在行高内居中有效字形区域
        const int shift = (fontHeight - effHeight) / 2;

        // ========== 空文本：原始引擎仍绘制输入光标（'_'） ==========
        const int cursorPos = iFontStyle;
        if (!*szText)
        {
            if (cursorPos != -1)
            {
                // 光标为 ASCII，原版位图模式下按原始字高居中并叠加原版基线偏移
                const int cursorY = iY + (extFont->UsesOriginalAscii(L'_')
                    ? (fontHeight - pFont->ori_height) / 2 + pFont->fr.baseyoffset : shift);

                if (is32bit)
                    drawChar<true>(pFont, pPcx, L'_', iX, cursorY, default_color, shadowColor);
                else
                    drawChar<false>(pFont, pPcx, L'_', iX, cursorY, default_color, shadowColor);
            }
            return;
        }

        // ========== 阶段二：获取布局（缓存命中 → 跳过拆行与颜色解析）==========
        const std::vector<cleanLine>& textLines =
            getOrCreateLayout(pFont, szText, iBoxWidth, default_color, highlight_color, is32bit);
        if (textLines.empty())
            return;

        // 诊断日志（[General].DebugLog，默认关闭）：按字体去重，每个字体记录前 8 次绘制，
        // 用于颜色/标签问题定位
        if (gDebugLog)
        {
            struct DrawDiagEntry
            {
                uintptr_t p16Addr;
                int count;
            };
            static DrawDiagEntry diag[16] = {};
            static int diagFonts = 0;

            const uintptr_t palAddr = reinterpret_cast<uintptr_t>(&pFont->p16);
            int slot = -1;
            for (int k = 0; k < diagFonts; ++k)
            {
                if (diag[k].p16Addr == palAddr)
                {
                    slot = k;
                    break;
                }
            }
            if (slot < 0 && diagFonts < 16)
            {
                slot = diagFonts++;
                diag[slot].p16Addr = palAddr;
                diag[slot].count = 0;
            }

            if (slot >= 0 && diag[slot].count < 8)
            {
                ++diag[slot].count;

                // 文本前 24 字节转 HEX（GBK 安全，不做字符解析）
                char snippet[49];
                int n = 0;
                for (; n < 24 && szText[n]; ++n)
                {
                    const unsigned char c = static_cast<unsigned char>(szText[n]);
                    snippet[n * 2] = "0123456789ABCDEF"[c >> 4];
                    snippet[n * 2 + 1] = "0123456789ABCDEF"[c & 0xF];
                }
                snippet[n * 2] = '\0';

                // 首行首个颜色标签的解析结果（stops 仅在文本含颜色标签时非空）
                unsigned tagPos = 0;
                unsigned tagColor = 0;
                unsigned tagCount = 0;
                if (!textLines[0].stops.empty())
                {
                    tagCount = static_cast<unsigned>(textLines[0].stops.size());
                    tagPos = static_cast<unsigned>(textLines[0].stops[0].byte_pos);
                    tagColor = static_cast<unsigned>(textLines[0].stops[0].color);
                }

                logInfo("绘制诊断[字体%d #%d]：idx=0x%X ci=%d def=0x%08X hi=0x%08X shadow=0x%08X "
                    "resType=%d c[13]=0x%04X c[255]=0x%04X mode=%d tag0=(%u,0x%08X,n%u) text=%s",
                    slot, diag[slot].count, static_cast<unsigned>(uColorIdx), static_cast<int>(ci),
                    static_cast<unsigned>(default_color), static_cast<unsigned>(highlight_color),
                    static_cast<unsigned>(shadowColor),
                    static_cast<int>(pFont->p16.resType),
                    static_cast<unsigned>(pFont->p16.Palette[13]),
                    static_cast<unsigned>(pFont->p16.Palette[255]),
                    gBitMode, tagPos, tagColor, tagCount, snippet);
            }
        }

        const int lineCount = static_cast<int>(textLines.size());

        // ========== 阶段三：垂直对齐 ==========
        int startY = 0;

        if (uAlignFlags & font::VERT_CENTER_JUSTIFIED)
        {
            uAlignFlags &= ~font::VERT_CENTER_JUSTIFIED;
            const int totalH = fontHeight * lineCount;
            if (totalH >= iBoxHeight)
            {
                if (iBoxHeight < 2 * fontHeight)
                    startY = (iBoxHeight - fontHeight) / 2;
            }
            else
            {
                startY = (iBoxHeight - totalH) / 2;
            }
        }
        if (uAlignFlags & font::BOTTOM_JUSTIFIED)
        {
            uAlignFlags &= ~font::BOTTOM_JUSTIFIED;
            const int totalH = fontHeight * lineCount;
            if (totalH < iBoxHeight)
                startY = iBoxHeight - totalH;
        }

        // ========== 阶段四：逐行绘制（按色深一次性分派，内循环完全内联）==========
        if (is32bit)
        {
            drawLines<true>(pFont, pPcx, textLines, iX, iY, startY, iBoxWidth, iBoxHeight,
                uAlignFlags, default_color, shadowColor, shift, fontHeight, cursorPos);
        }
        else
        {
            drawLines<false>(pFont, pPcx, textLines, iX, iY, startY, iBoxWidth, iBoxHeight,
                uAlignFlags, default_color, shadowColor, shift, fontHeight, cursorPos);
        }
    }

} // namespace H3FontExtension
