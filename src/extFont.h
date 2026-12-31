#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "glyphRasterizer.h"

namespace H3FontExtension
{
    /** @brief GBK 双字节首字节回退下限（GetCPInfo 不可用时的缺省判定范围） */
    constexpr uint8_t DBCS_SECTION = 0x81;

    /**
     * @brief 当前字符集代码页（H3CN.toml 的 [General].CodePage）
     *
     * 默认 0（系统 ANSI 代码页 GetACP）；预置 936（GBK 简体）/
     * 950（Big5 繁体）/949（EUC-KR 韩语）/932（Shift-JIS 日语）等，
     * InitEncodingTables 按此构建 DBCS 表。
     */
    extern uint32_t gCodePage;

    /** @brief DBCS 首字节判定表（1 = 该字节在当前代码页可为双字节首字节） */
    extern uint8_t gLeadByteTable[256];

    /** @brief DBCS 双字节 → wchar 查表（索引 (首字节 << 8) | 尾字节；0 = 非法组合） */
    extern wchar_t gDBCSWideTable[0x10000];

    /**
     * @brief 扩展字库（字形取模后端 + 字形/宽度缓存）
     *
     * 把系统字体渲染为游戏 .fnt 所需的字形位图与宽度：
     *   - Windows 7 及以上通过 DirectWrite 取字，Windows XP 回退 GDI
     *     （平台选择见 glyphRasterizer.h）
     *   - 字形覆盖度与字符宽度按需生成并缓存
     *
     * 字形缓存仅保存 alpha 通道（1 字节/像素）：绘制时前景色来自
     * 调色板，字形自身的 RGB 不参与混合，只用作透明度掩膜。
     */
    class extFont
    {
    public:
        /** @brief 字形池中每个字形前的包围盒头字节数（minX/minY/maxX/maxY 各 16 位） */
        static constexpr std::size_t GlyphHeaderBytes = 8;
        /** @brief 空字形（alpha 全零）包围盒哨兵（max 字段为 0xFFFF） */
        static constexpr uint32_t GlyphBoundsEmpty = 0xFFFFFFFFu;

        // ---- 字体度量（配置，绘制逻辑直接读取） ----
        int8_t height = 0;           ///< 字形渲染高度（em 像素）
        int    width = 0;            ///< 字形渲染宽度（像素，不含边距）
        bool   bold = false;         ///< 是否加粗（true = FW_BOLD）
        bool   anti_alias = true;    ///< 是否启用抗锯齿（子像素/ClearType）
        int    margin_left = 0;      ///< 左侧边距（像素）
        int    margin_right = 0;     ///< 右侧边距（像素）
        int    margin_bottom = 0;    ///< 底部额外扩展（像素），在自动行高之外再增加缓冲高度
        int    line_spacing = 0;     ///< 行间距（像素），增加行与行之间的额外空白
        int    glyph_width = 0;      ///< DIB 缓冲区宽度 = margin_left + width + margin_right
        int    effective_height = 0; ///< 实际字形缓冲高度（含自动行高扩展与底部边距）
        bool   draw_shadow = true;   ///< 是否绘制阴影
        bool   original_ascii = true;///< ASCII 字符（0x20-0x7E）是否使用原版 .fnt 位图字体
        bool   preload_common = false;///< 是否预渲染当前代码页常用字符（消除首次显示停顿）

        /**
         * @brief 返回有效字形高度
         *
         * = max(Height + MarginBottom, 字体完整行高)。字体完整行高由后端给出
         * （GDI 兼容 ascent + descent）；微软雅黑等行高大于 em 的字体会自动
         * 加高缓冲，避免字形底部被裁剪。
         */
        int EffectiveHeight() const
        {
            return effective_height > 0 ? effective_height : (height + margin_bottom);
        }

        /** @brief 扩展字库是否已成功加载（字形后端可用） */
        bool IsLoaded() const { return rasterizer != nullptr; }

        /** @brief 该字符是否走原版 ASCII 位图路径（开关开启且为可打印 ASCII） */
        bool UsesOriginalAscii(wchar_t ch) const { return original_ascii && ch >= 0x20 && ch <= 0x7E; }

        extFont() = default;

        /**
         * @brief 构造并加载系统字体
         * @param lpFileName    系统字体名（UTF-8；如 "SimSun"、"Microsoft YaHei"、"微软雅黑"）
         * @param iHeight       字形渲染高度（em 像素高度）
         * @param iWidth        字形渲染宽度
         * @param bBold         是否加粗
         * @param bAntiAlias    是否启用抗锯齿
         * @param iMarginLeft   左边距
         * @param iMarginRight  右边距
         * @param iMarginBottom 底部额外扩展（在自动行高之外再增加缓冲高度）
         * @param iLineSpacing  行间距（增加行与行之间的额外空白）
         * @param bDrawShadow   是否绘制阴影
         * @param bOriginalAscii ASCII 字符是否使用原版 .fnt 位图字体
         * @param bPreloadCommon 是否预渲染当前代码页常用字符（默认关闭）
         * @param fallbackFonts 主字体缺字时依次尝试的回退字体（UTF-8）
         */
        extFont(const char* lpFileName, int iHeight, int iWidth, bool bBold, bool bAntiAlias,
            int iMarginLeft, int iMarginRight, int iMarginBottom, int iLineSpacing, bool bDrawShadow,
            bool bOriginalAscii, bool bPreloadCommon = false,
            const std::vector<std::string>& fallbackFonts = {});

        ~extFont() = default;

        // 禁止拷贝（缓存与后端资源不可浅拷贝），允许移动
        extFont(const extFont&) = delete;
        extFont& operator=(const extFont&) = delete;
        extFont(extFont&& other) noexcept = default;
        extFont& operator=(extFont&& other) noexcept = default;

        /**
         * @brief 加载系统字体并初始化字形取模后端
         *
         * 字体名按 UTF-8 解析（可写中文名）；实际字形缓冲高度取
         * max(Height + MarginBottom, 字体完整行高)，避免行高大于 em 的字体被裁剪。
         * @return 加载成功返回 true；DirectWrite 初始化失败时自动回退 GDI
         */
        bool Load(const char* fontName, int iHeight, int iWidth, bool bBold, bool bAntiAlias,
            int iMarginLeft, int iMarginRight, int iMarginBottom, int iLineSpacing, bool bDrawShadow,
            bool bOriginalAscii, bool bPreloadCommon = false,
            const std::vector<std::string>& fallbackFonts = {});

        /**
         * @brief DBCS 双字节 → wchar_t 转换（查全局转换表）
         * @param lead  首字节
         * @param trail 尾字节
         * @return 转换结果；非法组合返回 0（调用前应先用 isDBCSLeadByte 验证）
         */
        static wchar_t DBCSToWchar(uint8_t lead, uint8_t trail);

        /**
         * @brief 单字节 → wchar_t 转换（按当前代码页）
         *
         * ASCII 原样返回；CP932 半角片假名（0xA1-0xDF）、CP936 欧元符号（0x80）
         * 等单字节扩展字符经 MultiByteToWideChar 转换，与原版按 wchar 取字形的
         * 扩展字体路径一致。无效字节回退原始字节值。
         */
        static wchar_t SingleByteToWchar(uint8_t byte);

        /**
         * @brief 判断字符是否在当前字符集可表示（不可表示 → 跳过以避方块）
         */
        static bool IsEncodableChar(wchar_t wch);

        /**
         * @brief 按代码页初始化编码表（插件 Init 时调用一次）
         *
         * 构建首字节判定表、双字节 → wchar 转换表与可表示字符集；
         * 传入 0 时使用系统 ANSI 代码页（GetACP）；代码页不可用时同样回退
         * 系统 ANSI 字符集，仅当系统代码页信息也获取失败时才回退 GBK 判定范围。
         */
        static void InitEncodingTables(uint32_t codePage);

        /**
         * @brief 获取字形的抗锯齿 alpha 掩膜（按需渲染 + 缓存）
         * @return glyph_width×EffectiveHeight 字节 alpha 数据指针，失败返回 nullptr
         */
        const uint8_t* GetGlyphAlpha(wchar_t ch);

        /**
         * @brief 获取字形的阴影掩膜（按需生成 + 缓存）
         *
         * 阴影掩膜与 alpha 掩膜同尺寸：像素值 = alpha，但字形自身右下方
         * 有覆盖（重叠）的位置置 0，避免阴影混入字形内部。预合成后渲染
         * 热路径不再逐像素读取相邻行数据。
         *
         * @return glyph_width×EffectiveHeight 字节掩膜指针，失败返回 nullptr
         */
        const uint8_t* GetGlyphShadow(wchar_t ch);

        /**
         * @brief 获取单个字符的步进宽度（advance width，含左右边距）
         * @note 首次调用时测量并缓存
         */
        int GetAdvanceWidth(wchar_t ch);

#ifdef H3CN_TESTS
        // 测试探针：只用于验证预渲染/缓存行为，不参与生产逻辑
        bool IsGlyphCached(wchar_t ch) const
        {
            return glyph_cache && glyph_cache[static_cast<uint16_t>(ch)] != nullptr;
        }
        bool IsShadowCached(wchar_t ch) const
        {
            return shadow_cache && shadow_cache[static_cast<uint16_t>(ch)] != nullptr;
        }
        bool IsAdvanceCached(wchar_t ch) const
        {
            return width_cache && width_cache[static_cast<uint16_t>(ch)] >= 0;
        }
#endif

    private:
        /**
         * @brief 按当前代码页预渲染常用字符（单字节可转换字符 + 代码页常用双字节区）
         *
         * 由 Load 在 PreloadCommon 开启时调用；字形生成结果进入常规字形/宽度缓存。
         */
        void preloadCommonGlyphs();

        /**
         * @brief 字形位图分配器
         *
         * 按固定大小分片分配（每片 1 MB），地址稳定、摊销分配开销，
         * 避免每个字形单独堆分配导致的内存碎片。
         */
        class glyphPool
        {
        public:
            void Init(std::size_t glyphBytes) { glyph_bytes = glyphBytes; }

            /**
             * @brief 分配 count 个连续字形块（首块前预留 GlyphHeaderBytes 字节包围盒头）
             * @return 字形数据起始指针（跳过包围盒头）；参数无效或内存耗尽返回 nullptr
             */
            uint8_t* Allocate(std::size_t count = 1);

        private:
            static constexpr std::size_t ChunkBytes = 1u << 20; // 1 MB
            std::vector<std::unique_ptr<uint8_t[]>> chunks;
            std::size_t used = 0;
            std::size_t glyph_bytes = 0;
        };

        std::unique_ptr<iGlyphRasterizer> rasterizer; ///< 字形取模后端（DirectWrite/GDI）
        glyphPool                         pool;       ///< 字形位图分配器
        std::unique_ptr<uint8_t*[]>       glyph_cache;  ///< 64K 字形指针表（nullptr = 未缓存）
        std::unique_ptr<uint8_t*[]>       shadow_cache; ///< 64K 阴影掩膜指针表（nullptr = 未生成）
        std::unique_ptr<int16_t[]>        width_cache;  ///< 64K 字符宽度表（0 = 未测量）
    };

} // namespace H3FontExtension
