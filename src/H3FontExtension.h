#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "emlParser.h"
#include "extFont.h"

#include <nh3api/core.hpp>
#include <nh3api/hd_mod.hpp>

namespace H3FontExtension
{
    /* 多字节编码说明
     * 双字节字符集按 H3CN.toml 的 [General].CodePage 在 init 构建运行时表
     * （默认 0 = 系统 ANSI GetACP）；预置 GBK(936)/Big5(950)/EUC-KR(949)/
     * Shift-JIS(932)，详见 extFont::InitEncodingTables。
     */

    // ============================================================
    // 常量定义
    // ============================================================

    /** @brief 阴影色在调色板中的索引（与原版 font::DrawCharacter 使用的索引 32 一致） */
    constexpr int ShadowColorIndex = 32;

    // ============================================================
    // 枚举
    // ============================================================

    /**
     * @brief 可见字符类型，用于文本扫描遍历
     */
    enum class tokenType : uint8_t {
        NEWLINE,    ///< 换行符 '\n'
        SPACE,      ///< 空格 ' '
        SINGLE_BYTE, ///< ASCII 单字节可见字符
        DOUBLE_BYTE, ///< 双字节字符（GBK 汉字等）
        IMAGE        ///< EML 内嵌 DEF 图片标签 {~>...}（宽度 = 占位宽度）
    };

    /**
     * @brief 图片 token 的布局度量（占位宽度/是否块级/占用行数）
     *
     * 由 ImageMetrics 注入实现填充，供折行与测量函数统一使用。
     */
    struct imageTokenMetrics
    {
        int width = 0;      ///< 占位宽度（像素）
        bool isBlock = false; ///< 是否块级图片（独占行、逐行切片）
        int numLines = 1;   ///< 块级图片占用的行数（行内图片恒为 1）
    };

    /**
     * @brief 布局结果中的内嵌图片锚点（cleanLine 内按 bytePos 升序排列）
     */
    struct imageAnchor
    {
        std::size_t bytePos = 0;    ///< 在 clean text 中的插入位置（绘制/推进用）
        int width = 0;              ///< 占位宽度（像素）
        int height = 0;             ///< 帧裁剪高度（像素）
        CSprite* sprite = nullptr;  ///< DEF 资源（游戏 sprite 对象）
        int group = 0;              ///< 帧组索引
        int frame = 0;              ///< 帧索引
        bool isBlock = false;       ///< 块级图片（独占行、逐行切片）
        bool mirror = false;        ///< 水平镜像
        int offsetX = 0;            ///< 水平偏移（占位框内居中留白）
        int offsetY = 0;            ///< 垂直偏移（块级切片的 valign/offset-y）
        int sliceStartY = 0;        ///< 绘制切片起始 Y（帧内坐标）
        int sliceHeight = 0;        ///< 切片总高（块级=height 属性/帧高；行内=帧高）
        int numLines = 1;           ///< 占用的行数（块级>1 时逐行切片）
        imageVAlign valign = imageVAlign::Middle; ///< 行内垂直对齐
    };

    // ============================================================
    // 数据结构
    // ============================================================

    /**
     * @brief 原始文本行（含颜色码，拆分后未预处理）
     */
    struct textLineStruct
    {
        std::string text;    ///< 行文本内容（含颜色码 {~...} / { / }）
        int line_width;      ///< 该行可见字符的总像素宽度
    };

    /**
     * @brief 扩展后的游戏字体结构体（比原始 font 多 8 字节）
     *
     * 通过修改游戏内存分配大小实现，额外字段存储原始高度和扩展字库指针。
     */
    struct fontExt : font
    {
        int      ori_height; ///< 原始字体高度（扩展前的 fr.height 值）
        extFont* ext_data;   ///< 关联的扩展字库指针
    };

    /**
     * @brief 颜色变更点：记录纯文本中某个字节偏移处的颜色切换
     */
    struct colorStop
    {
        std::size_t byte_pos; ///< 在 cleanText 中的字节偏移
        uint32_t  color;   ///< 切换后的渲染颜色（已转换为当前色深格式）
        uint8_t   alpha = 255; ///< 文本透明度（ERA EML 的 RRGGBBAA 末字节；默认不透明）
    };

    /**
     * @brief 预处理后的文本行
     *
     * 颜色码已从 text 中剥离，颜色信息独立存储在 stops 中。
     * 渲染时逐字节遍历 text，遇到 stop 点切换颜色，遇到图片锚点绘制 DEF。
     */
    struct cleanLine
    {
        std::string text;               ///< 纯可见字符（无颜色码、无控制字符）
        int         line_width;          ///< 该行可见字符 + 图片占位的总像素宽度
        int         align = -1;          ///< 行对齐（font::EJustify；-1 = 跟随游戏传入的对齐参数）
        std::vector<colorStop> stops;   ///< 按 byte_pos 升序排列的颜色变更点
        std::vector<uint16_t> advances; ///< 每个可见字符的步进宽度（布局阶段预计算，绘制期零测量）
        std::vector<imageAnchor> images; ///< 内嵌 DEF 图片锚点（按 bytePos 升序）
        /// 每个可见字符解析后的 alpha 掩膜指针（nullptr = 原版 .fnt 字形或无可用字形）；
        /// 由生产布局在创建时预热，绘制热路径不再逐字符查询字形缓存
        std::vector<const uint8_t*> glyphs;
    };

    // ============================================================
    // 内联工具函数
    // ============================================================

    /**
     * @brief 判断两个字节是否构成当前字符集下的合法双字节字符
     *
     * 按 InitEncodingTables 构建的转换表判定（GBK/Big5/EUC-KR/Shift-JIS 等）。
     * @param code     首字节
     * @param nextCode 尾字节
     * @return true 表示 code/nextCode 构成一个合法的双字节字符
     */
    inline static bool isDBCSLeadByte(uint8_t code, uint8_t nextCode)
    {
        return gDBCSWideTable[(code << 8) | nextCode] != 0;
    }

    /**
     * @brief 判断当前字节是否不是双字节首字节（ASCII/单字节符号/0xFF 填充）
     * @param code 当前字节
     * @return true 表示该字节按单字节处理
     */
    inline static bool isSingleByte(uint8_t code)
    {
        return gLeadByteTable[code] == 0;
    }

    /**
     * @brief 将 24 位 RGB888 颜色值转换为 16 位 RGB565 格式
     * @param color 32 位颜色值（仅低 24 位有效）
     * @return RGB565 格式的 16 位颜色值
     */
    constexpr inline static uint16_t rgb888ToRgb565(uint32_t color)
    {
        const uint32_t r = (color >> 16) & 0xFF;
        const uint32_t g = (color >> 8) & 0xFF;
        const uint32_t b = color & 0xFF;
        return static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
    }

    /**
     * @brief 将游戏颜色方案（font::TColor）转换为调色板索引
     *
     * 对应原版 font::GetColor / DrawStringExecute 的取色规则：
     *   - CUSTOM_COLOR（0x100）置位：低 8 位即调色板索引；
     *   - 否则：颜色方案编号 + 9（PRIMARY=1 → 调色板 10）。
     * 注意自定义颜色的掩码必须去掉 0x100，而不是清掉低位的 0x01。
     *
     * @param colorScheme 游戏传入的 font::TColor 值
     * @return 基准色的调色板索引（高亮色由调用方在该索引上 +1）
     */
    constexpr inline uint32_t fontColorIndex(uint32_t colorScheme)
    {
        if (colorScheme & static_cast<uint32_t>(font::CUSTOM_COLOR))
            return colorScheme & ~static_cast<uint32_t>(font::CUSTOM_COLOR);
        return colorScheme + 9;
    }

    // ============================================================
    // 公共 API
    // ============================================================

    /**
     * @brief 插件初始化入口
     *
     * 加载配置文件（位于插件 DLL 同目录，避免依赖进程工作目录），
     * 注册所有 Hook 函数。
     * @param hModule 插件自身模块句柄（由 DllMain 传入，用于定位配置文件）
     * @param gameEntryPoint 游戏可执行文件 PE 入口点（版本标识，仅用于日志）
     * @return 初始化是否成功
     */
    bool init(HMODULE hModule, uint32_t gameEntryPoint);

} // namespace H3FontExtension
