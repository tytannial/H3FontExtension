//===----------------------------------------------------------------------===//
// DirectWrite 字形光栅化后端（Windows 7 及以上）
//
// 动态加载 dwrite.dll（不引入导入表依赖，避免破坏 Windows XP 兼容），
// 通过 IDWriteGlyphRunAnalysis 获取 GDI 兼容的 alpha 纹理：
//   - 抗锯齿：GDI_NATURAL + CLEARTYPE_3x1（子像素三通道取最大值）
//   - 非抗锯齿：ALIASED + ALIASED_1x1
// 字体名来自 UTF-8 配置（可写中文名），统一转换为 UTF-16 后解析。
//===----------------------------------------------------------------------===//

#include "glyphRasterizer.h"

#include <Windows.h>
#include <dwrite.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <vector>

namespace H3FontExtension
{
    /** @brief DirectWrite 工厂创建函数类型（动态加载） */
    using DWriteCreateFactoryFn = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);

    /** @brief 获取 DWriteCreateFactory（进程内仅解析一次；dwrite.dll 不可用返回 nullptr） */
    static DWriteCreateFactoryFn getDWriteCreateFactory()
    {
        static DWriteCreateFactoryFn fn = []() -> DWriteCreateFactoryFn
        {
            HMODULE dwrite = ::LoadLibraryW(L"dwrite.dll");
            if (!dwrite)
                return nullptr;
            return reinterpret_cast<DWriteCreateFactoryFn>(
                ::GetProcAddress(dwrite, "DWriteCreateFactory"));
        }();
        return fn;
    }

    /**
     * @brief 按名称查找系统字体家族索引
     *
     * 先走 FindFamilyName；它未命中时再遍历所有字体家族的全部本地化名称。
     * 这样本地化中文名（如“微软雅黑”“宋体”）在任意系统语言下都能解析，
     * 不依赖 FindFamilyName 对当前用户语言的匹配范围。
     */
    static bool findFontFamilyIndex(IDWriteFontCollection* collection, const wchar_t* name, UINT32& index)
    {
        BOOL exists = FALSE;
        HRESULT hr = collection->FindFamilyName(name, &index, &exists);
        if (SUCCEEDED(hr) && exists)
            return true;

        const UINT32 familyCount = collection->GetFontFamilyCount();
        for (UINT32 familyIndex = 0; familyIndex < familyCount; ++familyIndex)
        {
            IDWriteFontFamily* candidate = nullptr;
            if (FAILED(collection->GetFontFamily(familyIndex, &candidate)) || !candidate)
                continue;

            bool matched = false;
            IDWriteLocalizedStrings* names = nullptr;
            if (SUCCEEDED(candidate->GetFamilyNames(&names)) && names)
            {
                const UINT32 nameCount = names->GetCount();
                for (UINT32 i = 0; i < nameCount && !matched; ++i)
                {
                    UINT32 length = 0;
                    if (FAILED(names->GetStringLength(i, &length)) || length == 0)
                        continue;
                    std::vector<wchar_t> localized(static_cast<std::size_t>(length) + 1, L'\0');
                    if (FAILED(names->GetString(i, localized.data(), length + 1)))
                        continue;
                    matched = ::_wcsicmp(localized.data(), name) == 0;
                }
                names->Release();
            }
            candidate->Release();

            if (matched)
            {
                index = familyIndex;
                return true;
            }
        }
        return false;
    }

    /** @brief DirectWrite 字形光栅化后端 */
    class dWriteGlyphRasterizer final : public iGlyphRasterizer
    {
        /** @brief 一个已解析的字体面（主字体在前，回退字体依次在后） */
        struct faceEntry
        {
            IDWriteFontFace* face = nullptr;
            float design_units_per_em = 0.0f;
        };

        /** @brief 字形查找结果缓存项（宽度测量与首次渲染共享同一次 DirectWrite 查询） */
        struct glyphLookup
        {
            bool valid = false;
            bool found = false;
            wchar_t ch = 0;
            UINT16 faceIndex = 0;
            UINT16 glyphIndex = 0;
            DWRITE_GLYPH_METRICS metrics = {};
        };

    public:
        ~dWriteGlyphRasterizer() override
        {
            for (faceEntry& entry : faces)
            {
                if (entry.face)
                    entry.face->Release();
            }
            if (collection)
                collection->Release();
            if (factory)
                factory->Release();
        }

        bool Initialize(const glyphRasterizerConfig& config) override;
        bool RenderGlyph(wchar_t ch, uint8_t* outAlpha) override;
        int GetAdvanceWidth(wchar_t ch) override;
        int GetRequiredHeight() const override { return required_height; }

    private:
        /** @brief 按家族索引创建字体面（指定粗细）并加入候选列表 */
        bool AddFaceByIndex(UINT32 familyIndex, bool bold);

        /** @brief 依次在主字体/回退字体中查找字符，返回首个含该字形的字体面与度量 */
        bool FindGlyph(wchar_t ch, std::size_t& faceIndex, UINT16& glyphIndex,
            DWRITE_GLYPH_METRICS& metrics) const;

        /** @brief 用已选定的字体面与字形度量渲染 alpha 掩膜 */
        bool RenderGlyphWithMetrics(const faceEntry& entry, UINT16 glyphIndex,
            const DWRITE_GLYPH_METRICS& metrics, uint8_t* outAlpha);

        /** @brief 渲染字形 alpha 纹理到覆盖度缓冲；子像素/灰度由 anti_alias 决定 */
        bool RenderGlyphTexture(IDWriteGlyphRunAnalysis* analysis, bool clearType, uint8_t* outAlpha);

        IDWriteFactory* factory = nullptr;
        IDWriteFontCollection* collection = nullptr;
        std::vector<faceEntry> faces;  ///< faces[0] 为主字体；其余为回退字体
        static constexpr std::size_t LookupCacheSize = 512;
        mutable std::array<glyphLookup, LookupCacheSize> lookup_cache = {};

        float font_size = 0.0f;         ///< em 尺寸（像素，按字形高度校准）
        float pixels_per_dip = 1.0f;     ///< DPI 缩放（游戏固定 96 DPI）
        float ascent = 0.0f;           ///< 基线相对缓冲顶部的像素距离
        int margin_left = 0;         ///< 左边距（glyph run 原点 X）
        int margin_right = 0;        ///< 右边距
        int buffer_width = 0;        ///< 字形缓冲宽度
        int buffer_height = 0;       ///< 字形缓冲高度
        int required_height = 0;     ///< GDI 兼容行高（ascent + descent，像素）
        bool anti_alias = true;      ///< 是否启用抗锯齿
        std::vector<uint8_t> texture_buffer; ///< 复用的 alpha 纹理暂存缓冲（避免每字形一次堆分配）
    };

    bool dWriteGlyphRasterizer::Initialize(const glyphRasterizerConfig& config)
    {
        DWriteCreateFactoryFn createFactory = getDWriteCreateFactory();
        if (!createFactory)
            return false;

        HRESULT hr = createFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(&factory));
        if (FAILED(hr) || !factory)
            return false;

        hr = factory->GetSystemFontCollection(&collection, FALSE);
        if (FAILED(hr) || !collection)
            return false;

        margin_left = config.margin_left;
        margin_right = config.margin_right;
        buffer_width = config.buffer_width;
        buffer_height = config.buffer_height;
        anti_alias = config.anti_alias;
        lookup_cache.fill(glyphLookup{});

        // 字号校准：GDI 路径 CreateFont(-height) 的负 lfHeight 指定的是字体 em 高度
        // （字符单元格高度减去内部行距，即 tmHeight - tmInternalLeading），而非
        // ascent + descent。宋体等传统中文字体的二者恰好相等，但微软雅黑等字体的
        // ascent + descent 大于 em：若据此缩小字号，渲染结果会明显小于 GDI。
        // 因此这里直接以像素高度作为 em 尺寸（pixels_per_dip = 1 时 1 DIP = 1 像素）。
        font_size = static_cast<float>(config.height_px) / pixels_per_dip;

        // 解析主字体；配置的字体名无效时回退宋体
        std::wstring primaryName;
        UINT32 primaryIndex = 0;
        if (!utf8ToWideString(config.font_name, primaryName)
            || !findFontFamilyIndex(collection, primaryName.c_str(), primaryIndex))
        {
            primaryName = L"SimSun";
            if (!findFontFamilyIndex(collection, primaryName.c_str(), primaryIndex))
                return false;
        }
        if (!AddFaceByIndex(primaryIndex, config.bold))
            return false;

        // GDI 兼容度量返回设计单位，换算为像素（缩放因子 = fontSize / designUnitsPerEm）；
        // ascent 为基线相对字符单元格顶部的像素距离
        const float toPixels = font_size / faces.front().design_units_per_em;
        DWRITE_FONT_METRICS gdi = {};
        hr = faces.front().face->GetGdiCompatibleMetrics(font_size, pixels_per_dip, nullptr, &gdi);
        if (FAILED(hr))
            return false;
        ascent = static_cast<float>(gdi.ascent) * toPixels;

        // 完整行高：GDI 会把 ascent/descent 各自取整到像素（tmAscent + tmDescent
        // = tmHeight）。微软雅黑 16px em 的 GDI 行高是 21px（17 + 4），远大于 em；
        // 仅按 Height 裁剪会把字形下部切掉。返回完整行高供调用方自动加高缓冲。
        const int ascentPx = static_cast<int>(std::floor(ascent + 0.5f));
        const int descentPx = static_cast<int>(std::floor(
            static_cast<float>(gdi.descent) * toPixels + 0.5f));
        required_height = ascentPx + descentPx;

        // 回退字体链：按配置顺序解析可用家族并加入候选列表；忽略不存在/重复的家族
        std::vector<UINT32> seenFamilies;
        seenFamilies.push_back(primaryIndex);
        for (const std::string& fallback : config.fallback_fonts)
        {
            if (fallback.empty())
                continue;
            std::wstring wideName;
            if (!utf8ToWideString(fallback.c_str(), wideName))
                continue;
            UINT32 familyIndex = 0;
            if (!findFontFamilyIndex(collection, wideName.c_str(), familyIndex))
                continue;
            if (std::find(seenFamilies.begin(), seenFamilies.end(), familyIndex) != seenFamilies.end())
                continue;
            if (AddFaceByIndex(familyIndex, config.bold))
                seenFamilies.push_back(familyIndex);
        }
        return true;
    }

    bool dWriteGlyphRasterizer::AddFaceByIndex(UINT32 familyIndex, bool bold)
    {
        IDWriteFontFamily* family = nullptr;
        HRESULT hr = collection->GetFontFamily(familyIndex, &family);
        if (FAILED(hr) || !family)
            return false;

        IDWriteFont* font = nullptr;
        const DWRITE_FONT_WEIGHT weight = bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
        hr = family->GetFirstMatchingFont(weight, DWRITE_FONT_STRETCH_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, &font);
        if (SUCCEEDED(hr) && font)
        {
            IDWriteFontFace* face = nullptr;
            hr = font->CreateFontFace(&face);
            if (SUCCEEDED(hr) && face)
            {
                DWRITE_FONT_METRICS design = {};
                face->GetMetrics(&design);
                if (design.designUnitsPerEm > 0)
                {
                    faceEntry entry;
                    entry.face = face;
                    entry.design_units_per_em = static_cast<float>(design.designUnitsPerEm);
                    faces.push_back(entry);
                    font->Release();
                    family->Release();
                    return true;
                }
                face->Release();
            }
        }
        if (font)
            font->Release();
        if (family)
            family->Release();
        return false;
    }

    bool dWriteGlyphRasterizer::FindGlyph(wchar_t ch, std::size_t& faceIndex, UINT16& glyphIndex,
        DWRITE_GLYPH_METRICS& metrics) const
    {
        glyphLookup& cached = lookup_cache[static_cast<uint16_t>(ch) % LookupCacheSize];
        if (cached.valid && cached.ch == ch)
        {
            if (!cached.found)
                return false;
            faceIndex = cached.faceIndex;
            glyphIndex = cached.glyphIndex;
            metrics = cached.metrics;
            return true;
        }

        cached = glyphLookup{};
        cached.valid = true;
        cached.ch = ch;
        const UINT32 codePoint = static_cast<UINT32>(static_cast<uint16_t>(ch));
        for (std::size_t i = 0; i < faces.size(); ++i)
        {
            const faceEntry& entry = faces[i];
            UINT16 candidateIndex = 0;
            if (FAILED(entry.face->GetGlyphIndices(&codePoint, 1, &candidateIndex))
                || candidateIndex == 0)
                continue;

            DWRITE_GLYPH_METRICS candidateMetrics = {};
            if (FAILED(entry.face->GetGdiCompatibleGlyphMetrics(font_size, pixels_per_dip, nullptr, FALSE,
                &candidateIndex, 1, &candidateMetrics, FALSE)))
                continue;

            faceIndex = i;
            glyphIndex = candidateIndex;
            metrics = candidateMetrics;
            cached.found = true;
            cached.faceIndex = static_cast<UINT16>(i);
            cached.glyphIndex = candidateIndex;
            cached.metrics = candidateMetrics;
            return true;
        }
        return false;
    }

    bool dWriteGlyphRasterizer::RenderGlyphTexture(IDWriteGlyphRunAnalysis* analysis,
        bool clearType, uint8_t* outAlpha)
    {
        const DWRITE_TEXTURE_TYPE textureType =
            clearType ? DWRITE_TEXTURE_CLEARTYPE_3x1 : DWRITE_TEXTURE_ALIASED_1x1;

        RECT bounds = {};
        HRESULT hr = analysis->GetAlphaTextureBounds(textureType, &bounds);
        if (FAILED(hr))
            return false;

        // 输出缓冲在 RenderGlyph 入口已清零，这里只需写入非零覆盖度
        const int textureWidth = bounds.right - bounds.left;
        const int textureHeight = bounds.bottom - bounds.top;
        if (textureWidth <= 0 || textureHeight <= 0)
            return true; // 空白字形（如空格）

        const size_t channels = clearType ? 3 : 1;
        const size_t textureBytes = static_cast<size_t>(textureWidth) * textureHeight * channels;
        // 复用本后端的纹理缓冲：预渲染/首次显示会连续光栅化大量字形，
        // 每个字形 new/delete 一次会带来可观的小块堆分配开销
        if (texture_buffer.size() < textureBytes)
            texture_buffer.resize(textureBytes);

        hr = analysis->CreateAlphaTexture(textureType, &bounds,
            texture_buffer.data(), static_cast<UINT32>(textureBytes));
        if (FAILED(hr))
            return false;

        // 纹理 (0,0) 为 glyph run 原点坐标系原点；bounds 为绝对坐标（已包含原点偏移），
        // 直接作为字形缓冲坐标使用，越界部分裁剪
        for (int y = 0; y < textureHeight; ++y)
        {
            const int dstY = bounds.top + y;
            if (dstY < 0 || dstY >= buffer_height)
                continue;

            uint8_t* dstRow = outAlpha + static_cast<size_t>(dstY) * buffer_width;
            for (int x = 0; x < textureWidth; ++x)
            {
                const int dstX = bounds.left + x;
                if (dstX < 0 || dstX >= buffer_width)
                    continue;

                if (clearType)
                {
                    // 子像素三通道取最大值作为覆盖度
                    const uint8_t* px = &texture_buffer[(static_cast<size_t>(y) * textureWidth + x) * 3];
                    dstRow[dstX] = (px[0] > px[1]) ? ((px[0] > px[2]) ? px[0] : px[2])
                                                   : ((px[1] > px[2]) ? px[1] : px[2]);
                }
                else
                {
                    dstRow[dstX] = texture_buffer[static_cast<size_t>(y) * textureWidth + x];
                }
            }
        }
        return true;
    }

    bool dWriteGlyphRasterizer::RenderGlyphWithMetrics(const faceEntry& entry, UINT16 glyphIndex,
        const DWRITE_GLYPH_METRICS& metrics, uint8_t* outAlpha)
    {
        const float toPixels = font_size / entry.design_units_per_em;
        const FLOAT advance = static_cast<FLOAT>(metrics.advanceWidth) * toPixels;
        const DWRITE_GLYPH_OFFSET offset = { 0.0f, 0.0f };
        DWRITE_GLYPH_RUN run = {};
        run.fontFace = entry.face;
        run.fontEmSize = font_size;
        run.glyphCount = 1;
        run.glyphIndices = &glyphIndex;
        run.glyphAdvances = &advance;
        run.glyphOffsets = &offset;
        run.isSideways = FALSE;
        run.bidiLevel = 0;

        const bool clearType = anti_alias;
        const DWRITE_RENDERING_MODE renderMode = clearType
            ? DWRITE_RENDERING_MODE_GDI_NATURAL
            : DWRITE_RENDERING_MODE_ALIASED;

        IDWriteGlyphRunAnalysis* analysis = nullptr;
        HRESULT hr = factory->CreateGlyphRunAnalysis(&run, pixels_per_dip, nullptr,
            renderMode, DWRITE_MEASURING_MODE_NATURAL,
            static_cast<FLOAT>(margin_left), ascent, &analysis);
        if (FAILED(hr) || !analysis)
            return false;

        const bool ok = RenderGlyphTexture(analysis, clearType, outAlpha);
        analysis->Release();
        return ok;
    }

    bool dWriteGlyphRasterizer::RenderGlyph(wchar_t ch, uint8_t* outAlpha)
    {
        if (!outAlpha || buffer_width <= 0 || buffer_height <= 0)
            return false;

        // 接口约定：无论成功与否都先清零输出缓冲。
        // （字体缺字形 / 分析对象创建失败时提前返回，调用方仍可能读取该缓冲）
        ::memset(outAlpha, 0, static_cast<size_t>(buffer_width) * buffer_height);
        if (faces.empty() || !factory)
            return false;

        std::size_t faceIndex = 0;
        UINT16 glyphIndex = 0;
        DWRITE_GLYPH_METRICS metrics = {};
        if (!FindGlyph(ch, faceIndex, glyphIndex, metrics))
            return false;

        return RenderGlyphWithMetrics(faces[faceIndex], glyphIndex, metrics, outAlpha);
    }

    int dWriteGlyphRasterizer::GetAdvanceWidth(wchar_t ch)
    {
        std::size_t faceIndex = 0;
        UINT16 glyphIndex = 0;
        DWRITE_GLYPH_METRICS metrics = {};
        if (!FindGlyph(ch, faceIndex, glyphIndex, metrics))
            return buffer_width; // 回退：无字形时使用缓冲宽度

        // GDI 兼容度量返回设计单位，换算为像素后四舍五入
        const float advance = static_cast<FLOAT>(metrics.advanceWidth)
            * (font_size / faces[faceIndex].design_units_per_em);
        return static_cast<int>(advance + 0.5f) + margin_left + margin_right;
    }

    std::unique_ptr<iGlyphRasterizer> createDWriteGlyphRasterizer()
    {
        if (!getDWriteCreateFactory())
            return nullptr;
        return std::make_unique<dWriteGlyphRasterizer>();
    }

} // namespace H3FontExtension
