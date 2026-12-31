//===----------------------------------------------------------------------===//
// extFont：扩展字库实现（字形取模后端封装 + 缓存）
//===----------------------------------------------------------------------===//

#include "extFont.h"

#include "log.h"

#include <Windows.h>
#include <algorithm>
#include <cstring>
#include <utility>

namespace H3FontExtension
{
    /** @brief 当前字符集代码页（默认 0 = 系统 ANSI，init 按 [General].CodePage 覆盖） */
    uint32_t gCodePage = 0;

    /** @brief DBCS 首字节判定表（1 = 可为双字节首字节） */
    uint8_t gLeadByteTable[256] = {};

    /** @brief DBCS 双字节 → wchar 转换表（0 = 非法组合） */
    wchar_t gDBCSWideTable[0x10000] = {};

    /** @brief 单字节 → wchar 转换表（按当前代码页；未转换的字节保持原值） */
    static wchar_t gSingleByteWideTable[256] = {};

    /**
     * @brief wchar_t → 当前字符集可表示 全局查表（0 = 不可表示）
     *
     * 初始化时扫描单字节非首字节区与全部双字节码位，得到精确的
     * 可表示字符集；绘制阶段 O(1) 查表跳过不可渲染字符。
     */
    static uint8_t gEncodableTable[0x10000];

    /** @brief 字形缓存哨兵：该字符无可用字形（与 nullptr「尚未渲染」区分） */
    static uint8_t* const kGlyphUnavailable = reinterpret_cast<uint8_t*>(static_cast<std::uintptr_t>(1));

    void extFont::InitEncodingTables(uint32_t codePage)
    {
        ::memset(gLeadByteTable, 0, sizeof(gLeadByteTable));
        ::memset(gDBCSWideTable, 0, sizeof(gDBCSWideTable));
        ::memset(gEncodableTable, 0, sizeof(gEncodableTable));

        // ---------- 首字节判定表：优先取系统代码页信息，失败回退系统 ANSI，最终回退 GBK 范围 ----------
        if (codePage == 0)
            codePage = ::GetACP();

        CPINFO cpInfo = {};
        if (!::GetCPInfo(codePage, &cpInfo))
        {
            // 配置的代码页不可用：回退当前系统 ANSI 字符集
            const UINT acp = ::GetACP();
            if (acp != codePage && ::GetCPInfo(acp, &cpInfo))
            {
                logInfo("代码页 %u 不可用，回退系统 ANSI 代码页 %u",
                    static_cast<unsigned>(codePage), static_cast<unsigned>(acp));
                codePage = acp;
            }
            else
            {
                logInfo("代码页 %u 与系统 ANSI 均不可用，回退 GBK 判定范围",
                    static_cast<unsigned>(codePage));
                codePage = 936;
                for (int c = DBCS_SECTION; c <= 0xFE; ++c)
                    gLeadByteTable[c] = 1;
            }
        }
        else
        {
            // CPINFO.LeadByte 为成对区间（闭区间），以 {0,0} 结束
            for (int i = 0; i + 1 < MAX_LEADBYTES && cpInfo.LeadByte[i] != 0; i += 2)
            {
                for (int c = cpInfo.LeadByte[i]; c <= cpInfo.LeadByte[i + 1]; ++c)
                    gLeadByteTable[c] = 1;
            }
        }
        gCodePage = codePage;

        // ---------- 单字节区：可打印 ASCII + 非首字节可转换字符 ----------
        // （如 CP932 半角片假名 0xA1-0xDF、CP936 欧元符号 0x80）
        for (int c = 0; c < 256; ++c)
            gSingleByteWideTable[c] = static_cast<wchar_t>(c);
        for (int c = 0x20; c <= 0xFF; ++c)
        {
            if (c == 0x7F || gLeadByteTable[c])
                continue;
            const char b = static_cast<char>(c);
            wchar_t wch = 0;
            if (::MultiByteToWideChar(gCodePage, 0, &b, 1, &wch, 1) == 1 && wch)
            {
                gSingleByteWideTable[c] = wch;
                gEncodableTable[wch] = 1;
            }
        }

        // ---------- 双字节区全扫描：填充转换表与可表示字符集 ----------
        // 严格模式（MB_ERR_INVALID_CHARS）精确区分非法组合；个别系统不支持该
        // 标志时（ERROR_INVALID_FLAGS）回退宽松扫描（XP 兼容）
        auto scanDBCS = [&](bool strict) -> bool
        {
            char pair[2];
            for (int lead = 0; lead <= 0xFF; ++lead)
            {
                if (!gLeadByteTable[lead])
                    continue;
                for (int trail = 0; trail <= 0xFF; ++trail)
                {
                    pair[0] = static_cast<char>(lead);
                    pair[1] = static_cast<char>(trail);
                    wchar_t wch = 0;
                    const DWORD flags = strict ? MB_ERR_INVALID_CHARS : 0;
                    if (::MultiByteToWideChar(gCodePage, flags, pair, 2, &wch, 1) == 1 && wch)
                    {
                        gDBCSWideTable[(lead << 8) | trail] = wch;
                        gEncodableTable[wch] = 1;
                    }
                    else if (strict && ::GetLastError() == ERROR_INVALID_FLAGS)
                    {
                        return false;
                    }
                }
            }
            return true;
        };

        if (!scanDBCS(true))
        {
            ::memset(gDBCSWideTable, 0, sizeof(gDBCSWideTable));
            ::memset(gEncodableTable, 0, sizeof(gEncodableTable));
            for (int c = 0x20; c <= 0xFF; ++c)
            {
                if (c == 0x7F || gLeadByteTable[c])
                    continue;
                const char b = static_cast<char>(c);
                wchar_t wch = 0;
                if (::MultiByteToWideChar(gCodePage, 0, &b, 1, &wch, 1) == 1 && wch)
                    gEncodableTable[wch] = 1;
            }
            scanDBCS(false);
        }
    }

    wchar_t extFont::DBCSToWchar(uint8_t lead, uint8_t trail)
    {
        return gDBCSWideTable[(lead << 8) | trail];
    }

    wchar_t extFont::SingleByteToWchar(uint8_t byte)
    {
        return gSingleByteWideTable[byte];
    }

    bool extFont::IsEncodableChar(wchar_t wch)
    {
        return gEncodableTable[wch] != 0;
    }

    uint8_t* extFont::glyphPool::Allocate(std::size_t count)
    {
        if (glyph_bytes == 0 || count == 0)
            return nullptr;

        // 对齐后预留 8 字节包围盒头：minX/minY/maxX/maxY（各 16 位）
        used = (used + 3u) & ~static_cast<std::size_t>(3u);
        const std::size_t needed = GlyphHeaderBytes + glyph_bytes * count;
        if (chunks.empty() || used + needed > ChunkBytes)
        {
            const std::size_t bytes = (needed > ChunkBytes) ? needed : ChunkBytes;
            chunks.push_back(std::make_unique<uint8_t[]>(bytes));
            used = 0;
        }

        uint8_t* base = chunks.back().get() + used;
        used += needed;
        return base + GlyphHeaderBytes;
    }

    extFont::extFont(const char* lpFileName, int iHeight, int iWidth, bool bBold, bool bAntiAlias,
        int iMarginLeft, int iMarginRight, int iMarginBottom, int iLineSpacing, bool bDrawShadow,
        bool bOriginalAscii, bool bPreloadCommon, const std::vector<std::string>& fallbackFonts)
    {
        Load(lpFileName, iHeight, iWidth, bBold, bAntiAlias,
            iMarginLeft, iMarginRight, iMarginBottom, iLineSpacing, bDrawShadow, bOriginalAscii,
            bPreloadCommon, fallbackFonts);
    }

    bool extFont::Load(const char* fontName, int iHeight, int iWidth, bool bBold, bool bAntiAlias,
        int iMarginLeft, int iMarginRight, int iMarginBottom, int iLineSpacing, bool bDrawShadow,
        bool bOriginalAscii, bool bPreloadCommon, const std::vector<std::string>& fallbackFonts)
    {
        this->height = static_cast<int8_t>(iHeight); // 核心字形高度（不含底部边距）
        this->width = iWidth;
        this->bold = bBold;
        this->anti_alias = bAntiAlias;
        this->margin_left = iMarginLeft;
        this->margin_right = iMarginRight;
        this->margin_bottom = iMarginBottom;
        this->line_spacing = iLineSpacing;
        this->draw_shadow = bDrawShadow;
        this->original_ascii = bOriginalAscii;
        this->preload_common = bPreloadCommon;
        this->glyph_width = iMarginLeft + iWidth + iMarginRight;

        const int bufferWidth = glyph_width;
        effective_height = iHeight + iMarginBottom;

        glyphRasterizerConfig config;
        config.font_name = fontName;
        config.height_px = iHeight;
        config.bold = bBold;
        config.anti_alias = bAntiAlias;
        config.margin_left = iMarginLeft;
        config.margin_right = iMarginRight;
        config.margin_bottom = iMarginBottom;
        config.buffer_width = bufferWidth;
        config.buffer_height = effective_height;
        config.fallback_fonts = fallbackFonts;

        auto initRasterizer = [&]() -> bool
        {
            // 字形取模后端：DirectWrite 优先，初始化失败回退 GDI
            rasterizer = createGlyphRasterizer();
            if (!rasterizer || !rasterizer->Initialize(config))
            {
                logInfo("DirectWrite 字形后端不可用，回退 GDI（字体 %s）", fontName);
                rasterizer = createGdiGlyphRasterizer();
                if (!rasterizer || !rasterizer->Initialize(config))
                    return false;
            }
            return true;
        };

        if (!initRasterizer())
        {
            logError("字形后端初始化失败（字体 %s，%d×%d）", fontName, iWidth, iHeight);
            rasterizer.reset();
            return false;
        }

        // 自动加高字形缓冲：部分字体（如 Microsoft YaHei）在 em = Height 时的
        // GDI 兼容行高（ascent + descent）大于 Height。只按 Height 裁剪会切掉字形
        // 底部（表现为文字整体下移、下半截不可见）。这里取
        // max(Height + MarginBottom, 字体完整行高) 作为实际字形缓冲高度。
        const int requiredHeight = rasterizer->GetRequiredHeight();
        if (requiredHeight > effective_height)
        {
            effective_height = requiredHeight;
            config.buffer_height = effective_height;
            if (!initRasterizer())
            {
                logError("字形后端初始化失败（字体 %s，%d×%d，行高 %d）",
                    fontName, iWidth, iHeight, effective_height);
                rasterizer.reset();
                return false;
            }
        }

        pool.Init(static_cast<std::size_t>(bufferWidth) * effective_height);
        glyph_cache = std::make_unique<uint8_t*[]>(0x10000);  // 值初始化 = nullptr
        shadow_cache = std::make_unique<uint8_t*[]>(0x10000); // 值初始化 = nullptr
        // 宽度缓存以 -1 表示"尚未测量"，与合法的 0 宽度（组合字符等）区分
        width_cache = std::make_unique<int16_t[]>(0x10000);
        std::fill_n(width_cache.get(), 0x10000, static_cast<int16_t>(-1));

        // 预缓存常用 ASCII 字形及宽度（原版位图模式下 ASCII 不经后端，无需预热）
        if (!bOriginalAscii)
        {
            for (wchar_t c = L' '; c <= L'~'; ++c)
            {
                GetGlyphAlpha(c);
                GetAdvanceWidth(c);
            }
        }

        // 可选：按当前代码页预渲染常用字符（消除首次显示中文的逐字光栅化停顿）
        if (bPreloadCommon)
            preloadCommonGlyphs();

        return true;
    }

    /** @brief 当前代码页的常用双字节码位区间（按编码字节序，0 = 无预置） */
    static std::pair<uint32_t, uint32_t> commonCharRange(uint32_t codePage)
    {
        switch (codePage)
        {
        case 936: return { 0xB0A1, 0xD7F9 }; // GBK 一级字库（常用汉字 3755）
        case 950: return { 0xA440, 0xC67E }; // Big5 第一字区（常用字约 5400）
        case 932: return { 0x889F, 0x9872 }; // Shift-JIS JIS 第一水准汉字约 2965
        case 949: return { 0xB0A1, 0xC8FE }; // UHC 常用谚文 2350 音节
        default:  return { 0, 0 };
        }
    }

    /**
     * @brief 按当前代码页预渲染常用字符（详见头文件声明）
     *
     * 范围 = 单字节可转换字符 + 当前代码页的常用双字节码位区间；
     * 区间内的非法码位由转换表过滤，代码页无预置区间时仅预渲染单字节字符。
     */
    void extFont::preloadCommonGlyphs()
    {
        if (!rasterizer || !glyph_cache)
            return;

        const DWORD startTick = ::GetTickCount();
        int glyphCount = 0;

        // 单字节可转换字符（可打印 ASCII、半角片假名、欧元符号等）
        for (int c = 0x20; c <= 0xFF; ++c)
        {
            if (gLeadByteTable[c] != 0)
                continue;
            // 必须走 SingleByteToWchar：CP932 半角片假名等单字节扩展字符
            // 的 Unicode 映射与字节值并不相同
            const wchar_t wch = SingleByteToWchar(static_cast<uint8_t>(c));
            if (!wch)
                continue;
            // OriginalAscii 下 ASCII 走原版 .fnt 位图，系统字形与宽度缓存不会被使用
            if (original_ascii && wch >= 0x20 && wch <= 0x7E)
                continue;
            if (GetGlyphAlpha(wch))
                ++glyphCount;
            GetAdvanceWidth(wch);
            if (draw_shadow)
                GetGlyphShadow(wch);
        }

        // 常用双字节区（按编码字节区间；同一 lead 内 trail 数值单调，端点对齐标准常用区）
        const auto [rangeFirst, rangeLast] = commonCharRange(gCodePage);
        if (rangeFirst != 0)
        {
            for (int lead = 0; lead <= 0xFF; ++lead)
            {
                if (gLeadByteTable[lead] == 0)
                    continue;
                for (int trail = 0; trail <= 0xFF; ++trail)
                {
                    const uint32_t code = (lead << 8) | trail;
                    if (code < rangeFirst || code > rangeLast)
                        continue;

                    const wchar_t wch = gDBCSWideTable[code];
                    if (!wch)
                        continue;
                    if (GetGlyphAlpha(wch))
                        ++glyphCount;
                    GetAdvanceWidth(wch);
                    if (draw_shadow)
                        GetGlyphShadow(wch);
                }
            }
        }
        else
        {
            logInfo("代码页 %u 无预置常用字符区，仅预渲染单字节字符",
                static_cast<unsigned>(gCodePage));
        }

        logInfo("字形预渲染完成：%d 个字符，耗时 %u ms", glyphCount,
            static_cast<unsigned>(::GetTickCount() - startTick));
    }

    const uint8_t* extFont::GetGlyphAlpha(wchar_t ch)
    {
        if (!rasterizer || !glyph_cache)
            return nullptr;

        // 扁平表直接命中；哨兵值表示该字无可用字形（负缓存）
        uint8_t*& slot = glyph_cache[static_cast<uint16_t>(ch)];
        if (slot == kGlyphUnavailable)
            return nullptr;
        if (slot)
            return slot;

        // 按需渲染（从字形池分配，地址稳定、无单独堆分配）；
        // 需要阴影的字体一次分配两个连续块（alpha + 阴影掩膜预留块）
        uint8_t* glyph = pool.Allocate(draw_shadow ? 2 : 1);
        if (!glyph)
            return nullptr;
        if (!rasterizer->RenderGlyph(ch, glyph))
        {
            // DirectWrite 对字体中不存在的字符返回 false。字形池不支持回收，
            // 若不记住失败结果，绘制热路径会每帧重复分配而泄漏字形池空间。
            slot = kGlyphUnavailable;
            return nullptr;
        }

        // 预计算非零 alpha 的包围盒（空字形标记为 GlyphBoundsEmpty），绘制时跳过空白区
        int minX = glyph_width;
        int minY = EffectiveHeight();
        int maxX = -1;
        int maxY = -1;
        for (int y = 0; y < EffectiveHeight(); ++y)
        {
            const uint8_t* row = glyph + static_cast<std::size_t>(y) * glyph_width;
            for (int x = 0; x < glyph_width; ++x)
            {
                if (row[x] == 0)
                    continue;
                if (x < minX) minX = x;
                if (x > maxX) maxX = x;
                if (y < minY) minY = y;
                if (y > maxY) maxY = y;
            }
        }
        uint32_t lo = GlyphBoundsEmpty;
        uint32_t hi = GlyphBoundsEmpty;
        if (maxX >= 0 && maxY >= 0)
        {
            lo = (static_cast<uint32_t>(minX) & 0xFFFFu)
                | ((static_cast<uint32_t>(minY) & 0xFFFFu) << 16);
            hi = (static_cast<uint32_t>(maxX) & 0xFFFFu)
                | ((static_cast<uint32_t>(maxY) & 0xFFFFu) << 16);
        }
        std::memcpy(glyph - GlyphHeaderBytes, &lo, sizeof(lo));
        std::memcpy(glyph - 4, &hi, sizeof(hi));

        slot = glyph;
        return slot;
    }

    int extFont::GetAdvanceWidth(wchar_t ch)
    {
        if (!rasterizer || !width_cache)
            return glyph_width; // 回退

        const int16_t cached = width_cache[static_cast<uint16_t>(ch)];
        if (cached >= 0)
            return cached;

        const int w = rasterizer->GetAdvanceWidth(ch);
        width_cache[static_cast<uint16_t>(ch)] = static_cast<int16_t>(w);
        return w;
    }

    const uint8_t* extFont::GetGlyphShadow(wchar_t ch)
    {
        if (!rasterizer || !shadow_cache || !draw_shadow)
            return nullptr;

        uint8_t*& slot = shadow_cache[static_cast<uint16_t>(ch)];
        if (slot)
            return slot;

        const uint8_t* alpha = GetGlyphAlpha(ch);
        if (!alpha)
            return nullptr;

        // 阴影掩膜位于 alpha 块相邻的预留块（GetGlyphAlpha 在 draw_shadow 时分配两块）
        const std::size_t glyphBytes = static_cast<std::size_t>(glyph_width) * EffectiveHeight();
        uint8_t* shadow = const_cast<uint8_t*>(alpha) + glyphBytes;

        // 预合成阴影掩膜：alpha 非零且右下方无覆盖（重叠）的位置保留覆盖度
        const int glyphW = glyph_width;
        const int glyphH = EffectiveHeight();
        for (int y = 0; y < glyphH; ++y)
        {
            const uint8_t* srcRow = alpha + static_cast<std::size_t>(y) * glyphW;
            uint8_t* dstRow = shadow + static_cast<std::size_t>(y) * glyphW;
            const uint8_t* belowRow = (y + 1 < glyphH) ? srcRow + glyphW : nullptr;

            for (int x = 0; x < glyphW; ++x)
            {
                const uint8_t a = srcRow[x];
                const bool overlapped = belowRow && (x + 1 < glyphW) && belowRow[x + 1];
                dstRow[x] = (a != 0 && !overlapped) ? a : 0;
            }
        }

        slot = shadow;
        return slot;
    }

} // namespace H3FontExtension
