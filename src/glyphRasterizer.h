#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace H3FontExtension
{
    /**
     * @brief 字形光栅化后端配置
     */
    struct glyphRasterizerConfig
    {
        const char* font_name = nullptr; ///< 系统字体名（如 "SimSun"）
        int  height_px = 0;              ///< 字号 em 高度（像素，正数）
        bool bold = false;               ///< 是否加粗
        bool anti_alias = true;          ///< 是否启用抗锯齿（子像素/ClearType）
        int  margin_left = 0;            ///< 左边距（渲染起点 X，像素）
        int  margin_right = 0;           ///< 右边距（像素）
        int  margin_bottom = 0;          ///< 底部额外扩展（像素）
        int  buffer_width = 0;           ///< 字形缓冲宽度（含左右边距）
        int  buffer_height = 0;          ///< 字形缓冲高度（含自动行高与底部扩展）
        /// 主字体缺字时依次尝试的回退字体（UTF-8 字体名；空列表 = 不回退）
        std::vector<std::string> fallback_fonts;
    };

    /**
     * @brief 字形光栅化后端接口（"取字符图"抽象层）
     *
     * 负责把单个字符渲染为覆盖度（alpha）位图，并测量字符步进宽度。
     * 平台实现：
     *   - GDI（Windows XP）：CreateFontA + TextOutW + DIB 像素提取
     *   - DirectWrite（Windows 7 及以上）：IDWriteFontFace + IDWriteGlyphRunAnalysis
     */
    class iGlyphRasterizer
    {
    public:
        virtual ~iGlyphRasterizer() = default;

        /** @brief 初始化后端；失败返回 false（由调用方决定是否回退其他实现） */
        virtual bool Initialize(const glyphRasterizerConfig& config) = 0;

        /**
         * @brief 把字符渲染到覆盖度缓冲
         *
         * 缓冲尺寸 = bufferWidth × bufferHeight（行主序单字节），
         * (0,0) 为字形缓冲左上角。实现负责清零缓冲后写入覆盖度
         * （0 = 完全透明，255 = 完全不透明）。
         *
         * @return 渲染成功返回 true；字符无可用字形时返回 false
         */
        virtual bool RenderGlyph(wchar_t ch, uint8_t* outAlpha) = 0;

        /** @brief 测量字符步进宽度（像素，含左右边距） */
        virtual int GetAdvanceWidth(wchar_t ch) = 0;

        /**
         * @brief 当前字号下完整行高（GDI 兼容 ascent + descent，像素）
         *
         * 部分字体的行高大于 em 高度（如 Microsoft YaHei 的 16px em 对应
         * 21px 行高）。调用方按此值加高字形缓冲，避免字形底部被裁剪。
         * 后端无法提供时返回 0（调用方保持原缓冲高度）。
         */
        virtual int GetRequiredHeight() const = 0;
    };

    /**
     * @brief 把 UTF-8 字符串转换为 UTF-16（宽字符）
     *
     * H3CN.toml 按 UTF-8 解析，ExtFont 既可写英文名（"Microsoft YaHei"），
     * 也可写本地化中文名（"微软雅黑"）。后端统一用宽字符 API 解析字体名，
     * 避免依赖系统 ANSI 代码页。
     *
     * @param utf8 UTF-8 输入（可为 nullptr）
     * @param out  输出 UTF-16 字符串；失败时清空
     * @return 转换成功且结果非空返回 true
     */
    bool utf8ToWideString(const char* utf8, std::wstring& out);

    /**
     * @brief 创建平台最优的字形光栅化后端
     *
     * Windows 7 及以上优先使用 DirectWrite（dwrite.dll 动态加载），
     * 不可用时回退到 GDI（Windows XP 路径）。
     */
    std::unique_ptr<iGlyphRasterizer> createGlyphRasterizer();

    // ---- 内部工厂（供 createGlyphRasterizer 选择实现） ----

    /** @brief 创建 GDI 后端（始终可用） */
    std::unique_ptr<iGlyphRasterizer> createGdiGlyphRasterizer();

    /** @brief 创建 DirectWrite 后端（dwrite.dll 不可用时返回 nullptr） */
    std::unique_ptr<iGlyphRasterizer> createDWriteGlyphRasterizer();

} // namespace H3FontExtension
