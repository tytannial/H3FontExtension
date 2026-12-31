//===----------------------------------------------------------------------===//
// GDI 字形光栅化后端（Windows XP 兼容路径）
//
// CreateFontW 创建字形字体（字体名由 UTF-8 转 UTF-16），TextOutW 绘制到 32-bit DIB，
// 提取 max(R,G,B) 作为覆盖度（ClearType 子像素取最大值保留边缘覆盖）。
//===----------------------------------------------------------------------===//

#include "glyphRasterizer.h"

#include <Windows.h>
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace H3FontExtension
{
    namespace
    {
        /** @brief GDI 是否安装了指定家族（CreateFont 对不存在的名字会静默替换，不能直接依赖） */
        bool isFontFamilyInstalled(const wchar_t* face)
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
    }

    /** @brief GDI 字形光栅化后端 */
    class gdiGlyphRasterizer final : public iGlyphRasterizer
    {
    public:
        ~gdiGlyphRasterizer() override { Release(); }

        bool Initialize(const glyphRasterizerConfig& config) override;
        bool RenderGlyph(wchar_t ch, uint8_t* outAlpha) override;
        int GetAdvanceWidth(wchar_t ch) override;
        int GetRequiredHeight() const override { return required_height; }

    private:
        /** @brief 创建 GDI 字体；指定字体名失败时回退宋体 */
        static HFONT CreateGdiFont(const std::wstring& fontName, int heightPx, int weight, uint32_t quality);

        /** @brief 选择第一个包含该字符的字体（主字体在前，回退字体依次尝试） */
        HFONT SelectGlyphFont(wchar_t ch, bool& found);

        /** @brief 释放全部 GDI 资源（先恢复原对象再删除，避免句柄泄漏） */
        void Release();

        HDC     hdc_glyph = nullptr;   ///< 字形渲染内存 DC
        HBITMAP hbm_glyph = nullptr;   ///< 字形渲染 32-bit DIB
        void*   glyph_bits = nullptr; ///< DIB 位图原始数据指针
        std::vector<HFONT> glyph_fonts; ///< GDI 字体句柄（主字体在前，回退字体依次在后）
        HGDIOBJ old_bitmap = nullptr; ///< DIB 选入 DC 前的原位图
        HGDIOBJ old_font = nullptr;   ///< 字体选入 DC 前的原字体
        int glyph_width = 0;           ///< 字形缓冲宽度（含左右边距）
        int effective_height = 0;      ///< 字形缓冲高度（含底部扩展）
        int margin_left = 0;           ///< 左边距
        int margin_right = 0;          ///< 右边距
        int required_height = 0;       ///< GDI 完整行高（tmHeight，像素）
    };

    HFONT gdiGlyphRasterizer::CreateGdiFont(const std::wstring& fontName, int heightPx, int weight, uint32_t quality)
    {
        // lfHeight 负值 = em 高度（像素），不包含行间距
        HFONT font = ::CreateFontW(-heightPx, 0, 0, 0, weight,
            FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, quality,
            DEFAULT_PITCH | FF_DONTCARE, fontName.c_str());

        if (!font)
        {
            // 回退：使用宋体
            font = ::CreateFontW(-heightPx, 0, 0, 0, weight,
                FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, quality,
                DEFAULT_PITCH | FF_DONTCARE, L"SimSun");
        }
        return font;
    }

    bool gdiGlyphRasterizer::Initialize(const glyphRasterizerConfig& config)
    {
        glyph_width = config.buffer_width;
        effective_height = config.buffer_height;
        margin_left = config.margin_left;
        margin_right = config.margin_right;

        // 创建 32-bit DIB section 作为字形渲染目标（top-down）
        BITMAPINFO bmi = {};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = glyph_width;
        bmi.bmiHeader.biHeight = -effective_height;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        HDC hdcScreen = ::GetDC(nullptr);
        hdc_glyph = ::CreateCompatibleDC(hdcScreen);
        ::ReleaseDC(nullptr, hdcScreen);
        if (!hdc_glyph)
            return false;

        hbm_glyph = ::CreateDIBSection(hdc_glyph, &bmi, DIB_RGB_COLORS, &glyph_bits, nullptr, 0);
        if (!hbm_glyph)
        {
            Release();
            return false;
        }

        old_bitmap = ::SelectObject(hdc_glyph, hbm_glyph);
        ::SetBkMode(hdc_glyph, TRANSPARENT);
        ::SetTextAlign(hdc_glyph, TA_TOP | TA_LEFT);
        ::SetTextColor(hdc_glyph, RGB(255, 255, 255)); // 固定白色绘制，alpha 掩膜提取只需覆盖度

        const int weight = config.bold ? FW_BOLD : FW_NORMAL;
        const uint32_t quality = config.anti_alias ? CLEARTYPE_QUALITY : NONANTIALIASED_QUALITY;

        // ExtFont 是 UTF-8（可写中文名）；CreateFontW 需要 UTF-16 字体名。
        // 转换失败时沿用回退字体（SimSun），避免把 UTF-8 字节按 ANSI 误读成乱码。
        std::wstring wideName;
        if (!utf8ToWideString(config.font_name, wideName))
            wideName = L"SimSun";
        HFONT primaryFont = CreateGdiFont(wideName, config.height_px, weight, quality);
        if (!primaryFont)
        {
            Release();
            return false;
        }
        glyph_fonts.push_back(primaryFont);

        // 回退字体：仅加入系统真实安装且与主字体不同的家族
        for (const std::string& fallback : config.fallback_fonts)
        {
            if (fallback.empty())
                continue;
            std::wstring fallbackName;
            if (!utf8ToWideString(fallback.c_str(), fallbackName))
                continue;
            if (_wcsicmp(fallbackName.c_str(), wideName.c_str()) == 0)
                continue;
            if (!isFontFamilyInstalled(fallbackName.c_str()))
                continue;
            HFONT font = CreateGdiFont(fallbackName, config.height_px, weight, quality);
            if (font)
                glyph_fonts.push_back(font);
        }
        old_font = ::SelectObject(hdc_glyph, primaryFont);

        // GDI 兼容行高：tmHeight = tmAscent + tmDescent，可能大于 em（Height）。
        // 例如微软雅黑 16px em 的 tmHeight 为 21px，调用方据此自动加高缓冲。
        TEXTMETRICW tm = {};
        required_height = (::GetTextMetricsW(hdc_glyph, &tm) && tm.tmHeight > 0)
            ? static_cast<int>(tm.tmHeight) : 0;
        return true;
    }

    HFONT gdiGlyphRasterizer::SelectGlyphFont(wchar_t ch, bool& found)
    {
        found = false;
        if (!hdc_glyph || glyph_fonts.empty())
            return nullptr;

        for (HFONT font : glyph_fonts)
        {
            ::SelectObject(hdc_glyph, font);
            WORD glyphIndex = 0;
            if (::GetGlyphIndicesW(hdc_glyph, &ch, 1, &glyphIndex, GGI_MARK_NONEXISTING_GLYPHS) != GDI_ERROR
                && glyphIndex != 0xFFFF)
            {
                found = true;
                return font;
            }
        }

        // 所有候选字体都缺字：保持主字体选中，交由调用方按缺字处理
        ::SelectObject(hdc_glyph, glyph_fonts.front());
        return glyph_fonts.front();
    }

    bool gdiGlyphRasterizer::RenderGlyph(wchar_t ch, uint8_t* outAlpha)
    {
        if (!hdc_glyph || !glyph_bits || !outAlpha)
            return false;

        // 清除背景：top-down DIB 是连续内存，直接 memset，无需创建 GDI 画刷
        ::memset(glyph_bits, 0, static_cast<size_t>(glyph_width) * effective_height * 4);

        bool found = false;
        SelectGlyphFont(ch, found);
        if (!found)
            return false; // 所有候选字体均缺字，由 extFont 负缓存

        // 以白色绘制字符（ClearType 会生成彩色子像素）
        ::TextOutW(hdc_glyph, margin_left, 0, &ch, 1);
        ::GdiFlush();

        // 提取 alpha 掩膜：max(R,G,B) 作为覆盖度
        const uint8_t* src = static_cast<const uint8_t*>(glyph_bits);
        const size_t pixelCount = static_cast<size_t>(glyph_width) * effective_height;
        for (size_t i = 0; i < pixelCount; ++i)
        {
            const uint8_t b = src[i * 4];
            const uint8_t g = src[i * 4 + 1];
            const uint8_t r = src[i * 4 + 2];
            outAlpha[i] = (r > g) ? ((r > b) ? r : b) : ((g > b) ? g : b);
        }
        return true;
    }

    int gdiGlyphRasterizer::GetAdvanceWidth(wchar_t ch)
    {
        if (!hdc_glyph)
            return glyph_width; // 回退

        bool found = false;
        SelectGlyphFont(ch, found);
        if (!found)
            return glyph_width; // 所有候选字体均缺字

        SIZE sz = { 0, 0 };
        ::GetTextExtentPoint32W(hdc_glyph, &ch, 1, &sz);
        return sz.cx + margin_left + margin_right;
    }

    void gdiGlyphRasterizer::Release()
    {
        if (hdc_glyph)
        {
            // 选入 DC 的对象必须先恢复原对象才能成功删除，否则 DeleteObject 静默失败导致 GDI 句柄泄漏
            if (old_font)
                ::SelectObject(hdc_glyph, old_font);
            for (HFONT font : glyph_fonts)
                ::DeleteObject(font);
            glyph_fonts.clear();
            old_font = nullptr;
            if (hbm_glyph)
            {
                if (old_bitmap)
                    ::SelectObject(hdc_glyph, old_bitmap);
                ::DeleteObject(hbm_glyph);
                hbm_glyph = nullptr;
                old_bitmap = nullptr;
                glyph_bits = nullptr;
            }
            ::DeleteDC(hdc_glyph);
            hdc_glyph = nullptr;
        }
        else
        {
            // DC 不存在（创建失败或已释放）：直接删除可能残留的独立对象
            for (HFONT font : glyph_fonts)
                ::DeleteObject(font);
            glyph_fonts.clear();
            if (hbm_glyph)
            {
                ::DeleteObject(hbm_glyph);
                hbm_glyph = nullptr;
                glyph_bits = nullptr;
            }
        }
    }

    std::unique_ptr<iGlyphRasterizer> createGdiGlyphRasterizer()
    {
        return std::make_unique<gdiGlyphRasterizer>();
    }

} // namespace H3FontExtension
