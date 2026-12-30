//===----------------------------------------------------------------------===//
// 聊天输入纯逻辑：DBCS 字符边界、输入法文本转换与插入
//
// 不依赖游戏进程，可被测试直接引用。字符边界按当前编码表
// （extFont::InitEncodingTables 构建）判定，因此覆盖 GBK/Big5/
// EUC-KR/Shift-JIS 等所有已配置的多字节字符集。
//===----------------------------------------------------------------------===//

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace H3FontExtension::chatInput
{
    /** @brief 从 pos 开始的字符字节数（合法双字节为 2，其余为 1） */
    std::size_t charLengthAt(const std::string& text, std::size_t pos);

    /** @brief 把任意字节位置归到所在字符的起始位置（pos 本身是边界则不变） */
    std::size_t normalizeCursor(const std::string& text, std::size_t pos);

    /** @brief normalizeCursor(pos) 之前一个完整字符的起始位置 */
    std::size_t previousBoundary(const std::string& text, std::size_t pos);

    /** @brief pos 所在字符之后的下一个字符起始位置 */
    std::size_t nextBoundary(const std::string& text, std::size_t pos);

    /**
     * @brief 输入法提交的 UTF-16 文本 → 游戏当前代码页的多字节文本
     *
     * 丢弃控制字符、单行聊天不能容纳的换行、会被字体颜色解析的 ASCII
     * 花括号，以及当前代码页无法表示的字符（不做 best-fit 替换）。
     * 非 BMP 字符（代理对）在 DBCS 代码页中不可表示，直接跳过。
     */
    std::string convertCommitText(const wchar_t* text, std::size_t length, uint32_t codePage);

    /** @brief 取 bytes 中不超过 maxBytes 且不截断双字节字符的最长前缀字节数 */
    std::size_t fitPrefixBytes(const std::string& bytes, std::size_t maxBytes);

    /**
     * @brief 在光标处插入一段已经按代码页编码的文本
     *
     * @param text        当前文本（输入/输出）
     * @param cursor      插入位置（输入/输出，按字节计；始终落在字符边界）
     * @param bytes       待插入的多字节文本
     * @param maxLength   插入后允许的最大字节数（缓冲区大小 - 1）
     * @param fits        可选约束：判断插入候选文本是否满足测量限制
     *                    （如单行文本的像素宽度），空回调表示不限制
     * @return 至少插入一个完整字符返回 true
     *
     * 超长或超宽时从待插入文本尾部按整字回退，不会拆开双字节字符。
     */
    bool insertText(std::string& text, std::size_t& cursor, const std::string& bytes,
        std::size_t maxLength, const std::function<bool(const std::string&)>& fits);

    /** @brief 聊天框导航/删除键的整字编辑结果 */
    struct editKeyResult
    {
        bool handled = false;      ///< true = 由本函数接管，不再交给原版按字节处理
        bool erase = false;        ///< true = 从 text 中删除 [eraseStart, eraseStart + eraseCount)
        std::size_t eraseStart = 0;
        std::size_t eraseCount = 0;
        std::size_t cursor = 0;    ///< 处理后的光标位置（字节）
    };

    /**
     * @brief 计算左/右/退格/Delete 在 DBCS 文本上的整字操作
     *
     * key 为原版 message.codeX：0x4B=Left、0x4D=Right、0x53=Delete、
     * 0x0E=Backspace（或已转换的 0x7F）。只有涉及双字节字符或光标位于
     * 字符中间时才返回 handled=true，其余保持原版行为。
     */
    editKeyResult evaluateEditKey(const std::string& text, std::size_t cursor, int key);
}
