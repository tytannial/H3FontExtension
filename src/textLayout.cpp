//===----------------------------------------------------------------------===//
// 文本布局与测量：颜色码解析、拆行、布局/测量缓存、宽度与行数 Hook
//
// 像素混合与字符绘制见 textRender.cpp，插件入口见 H3FontExtension.cpp。
//===----------------------------------------------------------------------===//

#include "H3FontExtensionInternal.h"

#include "defImage.h"
#include "eraCompat.h"
#include "eraText.h"
#include "log.h"
#include "textLayoutCore.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <utility>

namespace H3FontExtension
{
    // ============================================================
    // 全局状态（跨翻译单元共享，声明见 H3FontExtensionInternal.h）
    // ============================================================

    /** @brief 是否启用文本颜色功能 */
    bool gTextColorEnabled = true;

    /** @brief 命名颜色映射表（从配置文件加载；仅在布局缓存未命中的拆行/预处理阶段查询） */
    std::unordered_map<std::string, namedColor> gTextColorMap;

    /** @brief 文本框最小宽度限制 */
    int gBoxWidthMin = 0;

    /** @brief 文本框最大宽度限制 */
    int gBoxWidthMax = 0;

    /** @brief 当前色深模式：-1 = 尚未判定，0 = 16 位，1 = 32 位 */
    int gBitMode = -1;

    /**
     * @brief 游戏位深标志地址
     *
     * 原版 H3BitMode 读取的字节：HD Mod 在 32 位模式下运行时将其立即数补丁为 4，
     * 16 位模式保持原值，据此判断色深模式
     */
    constexpr uintptr_t GameBitDepthAddress = 0x5FA22B;

    // ============================================================
    // Section 2: 色深适配（布局/渲染共用的调色板取色）
    // ============================================================
    /** @brief 16 位色深：从调色板获取颜色 */
    static uint32_t __fastcall getColor16(const TPalette16& palette, int colorIdx)
    {
        return palette.Palette[colorIdx];
    }

    /** @brief RGB565 → RGB888 扩位（32 位色深下回退取色用） */
    static inline uint32_t rgb565ToRgb888(uint16_t c)
    {
        const uint32_t r = (c >> 11) & 0x1F;
        const uint32_t g = (c >> 5) & 0x3F;
        const uint32_t b = c & 0x1F;
        return ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
    }

    /**
     * @brief 32 位色深：从 HD Mod 32 位调色板获取颜色
     *
     * 注意：字体结构缓存的调色板指针（pFont->p16）可能仍指向 16 位调色板对象。
     * ERA/WoG 在 HD Mod 替换全局调色板之前加载字体，此时该对象的 +0x218 处是
     * 调色板最后两个颜色（RGB565 数据），而 HD::Palette 会把它当 pal32 指针
     * 解引用（如 0xFFFF07FF），导致访问违规（ERA 环境下实测崩溃）。
     *
     * 因此优先使用全局 32 位调色板；两个候选对象都不具备 HD 32 位资源类型时，
     * 回退到 16 位取色并扩位到 RGB888，保证 32 位渲染路径下颜色格式正确。
     */
    static uint32_t __fastcall getColor32(const TPalette16& palette, int colorIdx)
    {
        const TPalette16* src = (gGamePalette != nullptr && isHDMod32Bit(gGamePalette))
            ? gGamePalette
            : &palette;

        if (isHDMod32Bit(src))
            return reinterpret_cast<const HD::Palette*>(src)->data32()[colorIdx];

        return rgb565ToRgb888(palette.Palette[colorIdx]);
    }

    /** @brief 色深自适应：获取调色板颜色的函数指针（默认 16 位，DDraw 初始化后更新） */
    uint32_t(__fastcall* gGetColor)(const TPalette16& palette, int colorIdx) = getColor16;
    // ============================================================
    // Section 3: 文本扫描与处理
    // ============================================================

    /**
     * @brief 统一字符测宽入口（按字体配置分派原版位图 / 系统字体两条路径）
     *
     * 原版 ASCII 模式下可打印 ASCII（0x20-0x7E）的宽度取自游戏字体的
     * 间距表（leftMargin + span + rightMargin），与原版位图绘制一致；
     * 其余字符（GBK 汉字或全系统字体模式的 ASCII）走 extFont 的字形后端测量缓存
     * （DirectWrite，不可用时 GDI）。
     */
    static inline int charWidthPx(const fontExt* pFont, wchar_t ch)
    {
        if (pFont->ext_data->UsesOriginalAscii(ch))
        {
            const auto& spacing = pFont->fr.abc[static_cast<uint8_t>(ch)];
            return spacing.abcA + spacing.abcB + spacing.abcC;
        }
        return pFont->ext_data->GetAdvanceWidth(ch);
    }


    /** @brief 布局核心的生产测宽实现（绑定 fontExt 字形/间距表） */
    struct font_width
    {
        const fontExt* font;
        int operator()(wchar_t ch) const { return charWidthPx(font, ch); }
    };

    /**
     * @brief 布局核心的生产颜色解析实现（绑定命名颜色表与当前色深）
     *
     * 支持的颜色码：
     *   - 命名颜色（{~Red}，大小写不敏感，查 H3CN.toml 的 [TextColor] 表）
     *   - 十六进制（{~#RRGGBB} / {~RRGGBB} / {~RRGGBBAA}，可省略 #）
     *   - EML 复合标签（{~text color=Red align=center}，提取 color 属性）
     *
     * @param code     颜色码文本（{~ 与 } 之间的内容）
     * @param fallback 未命中时的回退颜色（默认色）
     * @param is32bit  是否 32 位色深（决定是否做 888→565 转换）
     */
    struct color_resolver
    {
        uint32_t operator()(const char* code, std::size_t len, uint32_t fallback, bool is32bit) const
        {
            if (len == 0)
                return fallback;

            // EML 复合标签 {~text color=X align=Y}：提取 color 属性值后按普通颜色码解析
            if (isEmlTextTag(code, len))
            {
                const char* value = nullptr;
                std::size_t valueLen = 0;
                if (!findEmlAttr(code + 4, len - 4, "color", 5, value, valueLen))
                    return fallback;
                return resolveValue(value, valueLen, fallback, is32bit);
            }

            return resolveValue(code, len, fallback, is32bit);
        }

        /**
         * @brief 解析颜色值：十六进制（6/8 位，可带 #）或命名颜色（大小写不敏感）
         *
         * 只取首个 token（空格为界）：ERA 允许颜色标签携带属性
         * （{~red align=center}），属性部分不参与颜色值解析。
         */
        uint32_t resolveValue(const char* code, std::size_t len, uint32_t fallback, bool is32bit) const
        {
            const std::size_t tokenLen = firstTokenLength(code, len);

            uint32_t rgb = 0;
            if (parseHexColorCode(code, tokenLen, rgb))
                return is32bit ? rgb : static_cast<uint32_t>(rgb888ToRgb565(rgb));

            std::string name(code, tokenLen);
            for (char& c : name)
                c = asciiToLower(c);
            const auto it = gTextColorMap.find(name);
            if (it == gTextColorMap.end())
                return fallback;
            return is32bit ? it->second.rgb888 : it->second.rgb565;
        }
    };

    /** @brief FNV-1a 64 位定长字节哈希（用于非零结尾的标签片段） */
    static uint64_t fnv1aHashN(const char* data, std::size_t len)
    {
        uint64_t h = 0xcbf29ce484222325ULL;
        for (std::size_t i = 0; i < len; ++i)
        {
            h ^= static_cast<uint8_t>(data[i]);
            h *= 0x100000001b3ULL;
        }
        return h;
    }

    /**
     * @brief 图片标签解析缓存（拆行/测量/预处理会重复解析同一标签）
     *
     * 固定 64 槽直接映射（无锁、无无限增长）：命中时零字符串分配；
     * 未命中时解析一次并存入槽位。
     */
    static bool parseInlineImageTagCached(const char* code, std::size_t len, inlineImageSpec& spec)
    {
        static constexpr std::size_t CacheSize = 64;
        struct cacheEntry
        {
            uint64_t hash = 0;
            std::string key;
            bool valid = false;
            inlineImageSpec spec;
        };
        static cacheEntry cache[CacheSize];

        const uint64_t hash = fnv1aHashN(code, len);
        cacheEntry& slot = cache[hash % CacheSize];
        if (slot.hash == hash && slot.key.size() == len
            && std::memcmp(slot.key.data(), code, len) == 0)
        {
            spec = slot.spec;
            return slot.valid;
        }

        inlineImageSpec parsed;
        const bool ok = parseInlineImageTag(code, len, parsed);
        slot.hash = hash;
        slot.key.assign(code, len);
        slot.valid = ok;
        slot.spec = std::move(parsed);
        return ok;
    }

    /** @brief 匹配 ERA 模式下尚未命中的 H3CN 命名颜色（兼容 SoD_SP 扩展色名） */
    static bool lookupH3cnColorName(const char* name, std::size_t len, uint32_t& rgb)
    {
        std::string key(name, len);
        for (char& c : key)
            c = asciiToLower(c);
        const auto it = gTextColorMap.find(key);
        if (it == gTextColorMap.end())
            return false;
        rgb = it->second.rgb888;
        return true;
    }

    /**
     * @brief ERA 模式下先把 EML 规范化为显式状态标签；原版环境零开销直接返回
     *
     * 规范化结果按原文缓存：同一段文本在一次对话框构建中会被多个测量 Hook
     * （行数/行宽/最长单词/换行宽）与最终拆行分别请求，避免重复规范化。
     * 直接映射 32 槽，命中时零拷贝返回缓存内的规范化文本。
     */
    static const char* normalizeEraText(const char* text)
    {
        if (!isEraEnvironment())
            return text;

        struct normalizedEntry
        {
            uint64_t hash = 0;
            std::string input;
            std::string output;
        };
        static constexpr std::size_t CacheSize = 32;
        static normalizedEntry cache[CacheSize];

        const uint64_t hash = fnv1aHashN(text, std::strlen(text));
        normalizedEntry& slot = cache[hash % CacheSize];
        if (slot.hash == hash && slot.input == text)
            return slot.output.c_str();

        std::string normalized;
        normalizeEraMarkup(text, normalized, lookupH3cnColorName, isEraOldClosingBracketOpt());
        slot.hash = hash;
        slot.input = text;
        slot.output.swap(normalized);
        return slot.output.c_str();
    }

    /**
     * @brief 解析并准备内嵌图片锚点公共数据（生产实现）
     *
     * 流程：解析 {~>...} 标签（带解析缓存）→ 加载 DEF（带缓存）→ 查询帧尺寸 →
     * 按 NBSP 占位宽度（fillChars = ceil(帧宽 / NBSP 宽)）填充锚点。
     *
     * @return 解析或资源加载失败返回 false（调用方按零宽跳过）
     */
    static bool prepareImageAnchor(const fontExt* pFont, const char* code, std::size_t len, imageAnchor& anchor)
    {
        inlineImageSpec spec;
        if (!parseInlineImageTagCached(code, len, spec))
            return false;

        CSprite* sprite = loadSpriteCached(spec.defName);
        if (!sprite)
            return false;

        int frameW = 0;
        int frameH = 0;
        if (!getFrameMetrics(sprite, spec.group, spec.frame, frameW, frameH))
            return false;

        const int nbsp = nbspWidth(*pFont);
        const int fillChars = (frameW + nbsp - 1) / nbsp;
        const int fontHeight = std::max(1, static_cast<int>(pFont->fr.height));

        anchor.sprite = sprite;
        anchor.group = spec.group;
        anchor.frame = spec.frame;
        anchor.width = fillChars * nbsp;
        anchor.height = frameH;
        anchor.offsetX = (anchor.width - frameW) / 2;
        anchor.isBlock = spec.isBlock;
        anchor.mirror = spec.mirror;
        anchor.valign = spec.valign;

        if (spec.isBlock)
        {
            // 与 ERA 一致：height 属性只决定行数与 valign/offset 计算，
            // 实际逐行切片仍按完整帧高进行（ToTaggedText 的切片公式使用
            // ImgBlock.Height，而不是 SliceHeight）。
            const int sliceAttrH = (spec.sliceHeight > 0) ? spec.sliceHeight : frameH;
            const int numLines = std::max(1, (sliceAttrH + fontHeight - 1) / fontHeight);

            int offY = 0;
            switch (spec.valign)
            {
            case imageVAlign::Bottom: offY = numLines * fontHeight - sliceAttrH; break;
            case imageVAlign::Middle: offY = (numLines * fontHeight - sliceAttrH) / 2; break;
            case imageVAlign::Top:
            default:                  offY = 0; break;
            }
            if (spec.hasOffsetY)
                offY = spec.offsetY;

            anchor.numLines = numLines;
            anchor.sliceStartY = 0; // 与 ERA 行重建公式一致（from-y 暂不支持）
            anchor.sliceHeight = frameH;
            anchor.offsetY = offY;
        }
        else
        {
            // 行内图片：完整帧，垂直对齐在绘制时按行高计算
            anchor.numLines = 1;
            anchor.sliceStartY = 0;
            anchor.sliceHeight = frameH;
            anchor.offsetY = 0;
        }
        return true;
    }

    /** @brief 生产图片度量实现（供折行/测量使用） */
    struct def_image_metrics
    {
        const fontExt* font;

        bool operator()(const char* code, std::size_t len, imageTokenMetrics& out) const
        {
            imageAnchor anchor;
            if (!prepareImageAnchor(font, code, len, anchor))
                return false;

            out.width = anchor.width;
            out.isBlock = anchor.isBlock;
            out.numLines = anchor.numLines;
            return true;
        }
    };

    /** @brief 生产图片锚点收集实现（供预处理阶段使用） */
    struct def_image_collector
    {
        const fontExt* font;

        bool operator()(const char* code, std::size_t len, imageAnchor& anchor) const
        {
            return prepareImageAnchor(font, code, len, anchor);
        }
    };

    /**
     * @brief 布局阶段解析每个可见字符的字形掩膜指针（绘制热路径缓存）
     *
     * 与 cleanLine.text 中的字符一一对应：
     *   - 原版 .fnt 位图 ASCII 或无可用字形 → nullptr
     *   - 系统字体字形 → GetGlyphAlpha 返回的 alpha 掩膜；需要阴影时同步预热
     *     相邻的阴影掩膜块（分配器在 draw_shadow 时为每个字形预留两块）
     *
     * 字形掩膜来自地址稳定的字形池且永不失效，因此可以安全地随布局缓存长期保存。
     */
    static void resolveLineGlyphs(const fontExt* pFont, cleanLine& line)
    {
        extFont* const font = pFont->ext_data;
        line.glyphs.clear();
        line.glyphs.reserve(line.advances.size());

        const char* const data = line.text.data();
        const std::size_t size = line.text.size();
        for (std::size_t i = 0; i < size; )
        {
            const uint8_t code = static_cast<uint8_t>(data[i]);
            wchar_t wch = 0;
            std::size_t step = 1;

            if (isSingleByte(code))
            {
                wch = extFont::SingleByteToWchar(code);
            }
            else if (i + 1 < size && isDBCSLeadByte(code, static_cast<uint8_t>(data[i + 1])))
            {
                wch = extFont::DBCSToWchar(code, static_cast<uint8_t>(data[i + 1]));
                step = 2;
            }
            else
            {
                // preprocessLine 会丢弃无效双字节首字节，这里仅作防御
                line.glyphs.push_back(nullptr);
                ++i;
                continue;
            }

            const uint8_t* alpha = nullptr;
            if (!(font->UsesOriginalAscii(wch) && pFont->Data) && extFont::IsEncodableChar(wch))
            {
                alpha = font->GetGlyphAlpha(wch);
                if (alpha && font->draw_shadow)
                    font->GetGlyphShadow(wch); // 预热阴影块，绘制时按 alpha + glyphBytes 直接取用
            }
            line.glyphs.push_back(alpha);
            i += step;
        }
    }
    // ============================================================
    // Section 4: 布局缓存
    // ============================================================
    //
    // UI 文本（按钮、状态栏、对话框等）每帧重绘但内容大多不变。
    // 缓存"拆行 + 颜色码剥离"的预处理结果，命中时跳过全部解析开销。
    // 键为 (文本内容 + 拆行宽度 + 字体 + 颜色 + 色深)，覆盖所有影响输出的输入。

    /** @brief 布局缓存条目 */
    struct layoutEntry
    {
        uint64_t hash = 0;             ///< 文本 FNV-1a 哈希（0 = 空槽位）
        std::string text;              ///< 原始文本（精确比较，防哈希碰撞误命中）
        extFont* font = nullptr;       ///< 扩展字库
        int box_width = 0;              ///< 拆行宽度
        uint32_t default_color = 0;        ///< 默认颜色（当前色深格式）
        uint32_t highlight_color = 0;      ///< 高亮颜色
        bool is32bit = false;          ///< 创建时的色深
        std::vector<cleanLine> lines;  ///< 预处理结果
    };

    static constexpr std::size_t LayoutCacheSize = 128;
    static layoutEntry g_LayoutCache[LayoutCacheSize];

    /** @brief FNV-1a 64 位字符串哈希 */
    static uint64_t fnv1aHash(const char* s)
    {
        uint64_t h = 0xcbf29ce484222325ULL;
        while (*s)
        {
            h ^= static_cast<uint8_t>(*s++);
            h *= 0x100000001b3ULL;
        }
        return h;
    }

    /** @brief 清空布局缓存（分辨率/色深切换、字体表重建时调用） */
    void clearLayoutCache()
    {
        for (auto& slot : g_LayoutCache)
        {
            slot.hash = 0;
            slot.font = nullptr;
            slot.text.clear();
            slot.lines.clear();
        }
    }

    /**
     * @brief 检测并更新色深模式（16/32 位）
     *
     * 判定依据（任一成立即为 32 位）：
     *   1. NH3API 的 HD Mod 兼容判定：全局调色板资源已被替换为 32 位调色板
     *      （isHDMod32Bit 检查资源的 RType_palette32 类型）
     *   2. 游戏位深标志：HD Mod 在 32 位模式下运行时将 0x5FA22B 处的位深立即数补丁为 4
     *
     * DDraw 初始化 hook 中调用一次，此后每次文本绘制前重新调用：
     * 绘制时机足够晚（HD Mod 已完全初始化），判定最可靠，并能感知运行中的色深切换。
     */
    void updateBitMode()
    {
        const TPalette16* pal = gGamePalette;
        const bool hd32 = (pal != nullptr) && isHDMod32Bit(pal);
        const uint8_t depthFlag = *reinterpret_cast<const uint8_t*>(GameBitDepthAddress);
        const bool is32 = hd32 || (depthFlag == 4);
        const int newMode = is32 ? 1 : 0;
        if (gBitMode != newMode)
        {
            gBitMode = newMode;
            gGetColor = is32 ? getColor32 : getColor16;
            clearLayoutCache();
            logInfo("色深模式：%s（全局调色板 0x%08X，resType=%d，HD32=%d，位深标志=%u）",
                is32 ? "32 位" : "16 位",
                static_cast<unsigned>(reinterpret_cast<uintptr_t>(pal)),
                pal ? static_cast<int>(pal->resType) : -1,
                hd32 ? 1 : 0,
                static_cast<unsigned>(depthFlag));
        }
    }

    /**
     * @brief 获取文本的预处理布局（缓存命中则零解析，未命中则构建并填充缓存）
     */
    const std::vector<cleanLine>& getOrCreateLayout(fontExt* pFont, const char* szText, int iBoxWidth,
        uint32_t default_color, uint32_t highlight_color, bool is32bit)
    {
        auto* extFont = pFont->ext_data;
        const uint64_t hash = fnv1aHash(szText);
        layoutEntry& slot = g_LayoutCache[hash % LayoutCacheSize];

        if (slot.hash == hash
            && slot.font == extFont
            && slot.box_width == iBoxWidth
            && slot.default_color == default_color
            && slot.highlight_color == highlight_color
            && slot.is32bit == is32bit
            && slot.text == szText)
        {
            return slot.lines;
        }

        // 未命中：重建该槽位
        slot.hash = hash;
        slot.text = szText;
        slot.font = extFont;
        slot.box_width = iBoxWidth;
        slot.default_color = default_color;
        slot.highlight_color = highlight_color;
        slot.is32bit = is32bit;

        // 函数级复用缓冲（跨调用保留容量，避免每帧堆分配；不与其他入口共享）
        static std::vector<textLineStruct> scratch;
        scratch.clear();
        const char* const layoutText = normalizeEraText(szText);
        splitTextIntoLines(font_width{pFont}, def_image_metrics{pFont}, gTextColorEnabled, layoutText, iBoxWidth, scratch);

        slot.lines.clear();
        slot.lines.reserve(scratch.size());
        for (const auto& rawLine : scratch)
        {
            slot.lines.emplace_back();
            preprocessLine(font_width{pFont}, color_resolver{}, def_image_collector{pFont}, gTextColorEnabled, rawLine, default_color, highlight_color, is32bit, slot.lines.back());
            resolveLineGlyphs(pFont, slot.lines.back());
        }
        return slot.lines;
    }
    // ============================================================
    // Section 6: Hook 包装函数
    // ============================================================
    //
    // 以下函数是对游戏引擎原始字体接口的 Hook 替换（DIRECT_ 模式）：
    // 签名与原始函数完全一致（__fastcall + dummy edx 等价 __thiscall，无 HiHook* 首参），
    // 内部使用 fontExt 扩展字体实现中文支持。

    // ---- 测量结果缓存 ----
    // 输入框绘制、对话框尺寸计算会频繁调用测量类 Hook；
    // 文本不变时直接复用结果，避免重复遍历解析。

    /** @brief 测量缓存条目 */
    struct measureCacheEntry
    {
        uint64_t hash = 0;             ///< 文本 FNV-1a 哈希（0 = 空槽位）
        std::string text;              ///< 原始文本（精确比较，防哈希碰撞误命中）
        const extFont* font = nullptr; ///< 创建时的扩展字库
        int box_width = 0;              ///< 拆行宽度（不涉及的测量恒为 0）
        int value = 0;                 ///< 测量结果
        bool eraTextMode = false;      ///< 是否按 ERA EML 文本模式测量
    };

    static constexpr std::size_t MeasureCacheSize = 64;

    /**
     * @brief 应用 [MessageBox] 宽度约束
     *
     * 逐个边界处理，避免 DDraw 初始化前 BoxWidthMax 仍为 -1 时
     * std::clamp(min, max) 出现 min > max 的未定义行为。
     */
    static int clampBoxWidth(int width)
    {
        if (gBoxWidthMin > 0 && width < gBoxWidthMin)
            width = gBoxWidthMin;
        if (gBoxWidthMax >= 0 && width > gBoxWidthMax)
            width = gBoxWidthMax;
        return width;
    }

    /**
     * @brief 带缓存的测量入口（直接映射缓存，键 = 文本 + 字体 + 宽度）
     */
    template <typename ComputeFunc>
    static int cachedMeasure(measureCacheEntry(&cache)[MeasureCacheSize],
        fontExt* pFont, const char* text, int box_width, ComputeFunc&& compute)
    {
        const uint64_t hash = fnv1aHash(text);
        measureCacheEntry& slot = cache[hash % MeasureCacheSize];

        if (slot.hash == hash
            && slot.font == pFont->ext_data
            && slot.box_width == box_width
            && slot.eraTextMode == isEraEnvironment()
            && slot.text == text)
        {
            return slot.value;
        }

        slot.hash = hash;
        slot.text = text;
        slot.font = pFont->ext_data;
        slot.box_width = box_width;
        slot.eraTextMode = isEraEnvironment();
        slot.value = compute();
        return slot.value;
    }

    /**
     * @brief Hook: 将文本拆分为多行（返回 exe_vector<exe_string>）
     *
     * 替换游戏原始的文本拆分逻辑，支持双字节字符和颜色码。
     */
    void __fastcall H3Font_SplitTextIntoLines(fontExt* pFont, void* /*edx*/, const char* szText, const int iBoxWidth,
        exe_vector<exe_string>& lines)
    {
        lines.clear();

        if (!szText || !*szText || !pFont->ext_data)
            return;

        // 独立复用缓冲（不与布局缓存的拆行缓冲共享，避免潜在重入相互踩踏）
        static std::vector<textLineStruct> scratch;
        scratch.clear();
        const char* const layoutText = normalizeEraText(szText);
        splitTextIntoLines(font_width{pFont}, def_image_metrics{pFont}, gTextColorEnabled, layoutText, iBoxWidth, scratch);
        for (const auto& line : scratch)
        {
            lines.emplace_back(line.text.c_str());
        }
    }

    /**
     * @brief Hook: 计算文本中最长单词的宽度
     *
     * 用于消息框等需要根据内容自适应宽度的场景。
     * 结果受 gBoxWidthMin / gBoxWidthMax 约束。
     */
    int __fastcall H3Font_GetWordWidth(fontExt* pFont, void* /*edx*/, const char* szText)
    {
        if (!szText || !*szText || !pFont->ext_data)
            return 0;

        static measureCacheEntry cache[MeasureCacheSize];
        return cachedMeasure(cache, pFont, szText, 0, [&]()
        {
            int maxWidth = 0;
            int wordWidth = 0;

            forEachVisibleChar(font_width{pFont}, def_image_metrics{pFont}, szText,
                [&](tokenType type, int width, int /*bytes*/, const char* /*code*/, std::size_t /*codeLen*/)
                {
                    if (type == tokenType::NEWLINE || type == tokenType::SPACE || type == tokenType::DOUBLE_BYTE)
                    {
                        if (wordWidth > maxWidth)
                            maxWidth = wordWidth;
                        wordWidth = 0;
                    }
                    else
                    {
                        wordWidth += width;
                    }
                    return true;
                });

            if (wordWidth > maxWidth)
                maxWidth = wordWidth;
            return clampBoxWidth(maxWidth);
        });
    }

    /**
     * @brief Hook: 计算文本在指定宽度下的实际换行后最大行宽
     *
     * 模拟换行行为，返回所有行中最宽一行的像素宽度。
     */
    int __fastcall H3Font_GetLineWrapWidth(fontExt* pFont, void* /*edx*/, const char* szText, int iBoxWidth)
    {
        if (!szText || !*szText || !pFont->ext_data)
            return 0;

        static measureCacheEntry cache[MeasureCacheSize];
        return cachedMeasure(cache, pFont, szText, iBoxWidth, [&]()
        {
            const char* const layoutText = normalizeEraText(szText);
            // 复用实际拆行算法（原版 LongestWrappedLineWidth 与 fillLinesVector 同规则）
            return measureWrappedLines(font_width{pFont}, def_image_metrics{pFont},
                gTextColorEnabled, layoutText, iBoxWidth).maxWidth;
        });
    }

    /**
     * @brief Hook: 计算文本在指定宽度下的总行数
     */
    int __fastcall H3Font_GetLineCount(fontExt* pFont, void* /*edx*/, const char* szText, int iBoxWidth)
    {
        if (!szText || !*szText || !pFont->ext_data)
            return 0;

        static measureCacheEntry cache[MeasureCacheSize];
        return cachedMeasure(cache, pFont, szText, iBoxWidth, [&]()
        {
            const char* const layoutText = normalizeEraText(szText);
            // 复用实际拆行算法（原版 LineLength 与 fillLinesVector 同规则）
            return measureWrappedLines(font_width{pFont}, def_image_metrics{pFont},
                gTextColorEnabled, layoutText, iBoxWidth).count;
        });
    }

    /**
     * @brief Hook: 计算文本首行的像素宽度（遇换行符停止）
     *
     * 原始引擎实现按字节查 abc 表，对 GBK 双字节字符宽度计算错误。
     * 该函数被消息框特殊文本宽度计算（DoNormalDialog）、文本输入框
     * 裁剪/滚动偏移（textEntryWidget）等使用，替换后中文字符宽度准确。
     */
    int __fastcall H3Font_LineWidth(fontExt* pFont, void* /*edx*/, const char* szText)
    {
        if (!szText || !*szText || !pFont->ext_data)
            return 0;

        static measureCacheEntry cache[MeasureCacheSize];
        return cachedMeasure(cache, pFont, szText, 0, [&]()
        {
            int line_width = 0;
            forEachVisibleChar(font_width{pFont}, def_image_metrics{pFont}, szText,
                [&](tokenType type, int width, int /*bytes*/, const char* /*code*/, std::size_t /*codeLen*/)
                {
                    if (type == tokenType::NEWLINE)
                        return false;
                    line_width += width;
                    return true;
                });
            return line_width;
        });
    }

    /**
     * @brief Hook: 计算文本中最长行的像素宽度（不换行）
     */
    int __fastcall H3Font_GetLineWidth(fontExt* pFont, void* /*edx*/, const char* szText)
    {
        if (!szText || !*szText || !pFont->ext_data)
            return 0;

        static measureCacheEntry cache[MeasureCacheSize];
        return cachedMeasure(cache, pFont, szText, 0, [&]()
        {
            int maxWidth = 0;
            int line_width = 0;

            forEachVisibleChar(font_width{pFont}, def_image_metrics{pFont}, szText,
                [&](tokenType type, int width, int /*bytes*/, const char* /*code*/, std::size_t /*codeLen*/)
                {
                    if (type == tokenType::NEWLINE)
                    {
                        if (line_width > maxWidth)
                            maxWidth = line_width;
                        line_width = 0;
                    }
                    else
                    {
                        line_width += width;
                    }
                    return true;
                });

            if (line_width > maxWidth)
                maxWidth = line_width;
            return maxWidth;
        });
    }

    /**
     * @brief Hook: 计算字符串的总像素宽度（单行累计）
     *
     * 原版按单字节查 abc 表，对 GBK 文本宽度计算错误。该函数被
     * TBuyBuildWindow::set_prerequisite_text（先决条件文本折行位置判断）与
     * type_map_creation_bar（地图加载进度条文本控件宽度）调用。
     */
    int __fastcall H3Font_GetStringWidth(fontExt* pFont, void* /*edx*/, const char* szText)
    {
        if (!szText || !*szText || !pFont->ext_data)
            return 0;

        static measureCacheEntry cache[MeasureCacheSize];
        return cachedMeasure(cache, pFont, szText, 0, [&]()
        {
            int totalWidth = 0;
            forEachVisibleChar(font_width{pFont}, def_image_metrics{pFont}, szText,
                [&](tokenType /*type*/, int width, int /*bytes*/, const char* /*code*/, std::size_t /*codeLen*/)
                {
                    totalWidth += width;
                    return true;
                });
            return totalWidth;
        });
    }

    /**
     * @brief Hook: 单字节字符宽度查询（DBCS 感知状态机）
     *
     * 原版实现按单字节查 abc 表；唯一调用者 type_dialog_icon::set 会逐字节
     * 顺序遍历字符串并累加宽度。本实现以"待配对首字节"状态处理双字节字符：
     * 首字节挂起并返回 0，配对到合法尾字节时返回扩展字形的步进宽度；
     * ASCII 与原版一致。
     *
     * 字符编码判定统一走 isSingleByte/isDBCSLeadByte/DBCSToWchar；实际代码页
     * 由 H3CN.toml 的 [General].CodePage 配置（默认 936/GBK）。
     */
    int __fastcall H3Font_GetCharacterWidth(fontExt* pFont, void* /*edx*/, uint8_t currChar)
    {
        // 待配对的 DBCS 首字节（0 = 无）；调用者顺序遍历保证配对顺序
        static uint8_t pendingLead = 0;

        const uint8_t lead = pendingLead;
        pendingLead = 0;

        // 尾字节：配对成功，返回整个双字节字符的宽度
        if (lead != 0 && isDBCSLeadByte(lead, currChar))
        {
            return pFont->ext_data
                ? pFont->ext_data->GetAdvanceWidth(extFont::DBCSToWchar(lead, currChar))
                : 0;
        }

        // DBCS 首字节：挂起，宽度延迟到尾字节返回
        if (!isSingleByte(currChar))
        {
            pendingLead = currChar;
            return 0;
        }

        // 单字节扩展字符（CP932 半角片假名、CP936 欧元符号等）与绘制路径
        // 一致走扩展字库宽度；仅原版 ASCII 位图路径查询游戏字体表。
        if (pFont->ext_data)
        {
            const wchar_t wch = extFont::SingleByteToWchar(currChar);
            if (!pFont->ext_data->UsesOriginalAscii(wch))
                return pFont->ext_data->GetAdvanceWidth(wch);
        }
        const auto& spacing = pFont->fr.abc[currChar];
        return spacing.abcA + spacing.abcB + spacing.abcC;
    }

} // namespace H3FontExtension
