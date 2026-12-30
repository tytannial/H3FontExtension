//===----------------------------------------------------------------------===//
// 聊天输入纯逻辑实现
//===----------------------------------------------------------------------===//

#include "chatInputCore.h"

#include "extFont.h"

#include <Windows.h>

#include <algorithm>

namespace H3FontExtension::chatInput
{
    namespace
    {
        /** @brief pos 处是否为一个合法的当前代码页双字节字符 */
        bool isDBCSAt(const std::string& text, std::size_t pos)
        {
            if (pos + 1 >= text.size())
                return false;

            const std::uint32_t lead = static_cast<std::uint8_t>(text[pos]);
            const std::uint32_t trail = static_cast<std::uint8_t>(text[pos + 1]);
            return gDBCSWideTable[(lead << 8) | trail] != 0;
        }
    }

    std::size_t charLengthAt(const std::string& text, std::size_t pos)
    {
        return isDBCSAt(text, pos) ? 2 : 1;
    }

    std::size_t normalizeCursor(const std::string& text, std::size_t pos)
    {
        if (pos > text.size())
            pos = text.size();

        std::size_t current = 0;
        while (current < pos)
        {
            const std::size_t next = current + charLengthAt(text, current);
            if (next > pos)
                return current;
            current = next;
        }
        return current;
    }

    std::size_t previousBoundary(const std::string& text, std::size_t pos)
    {
        const std::size_t normalized = normalizeCursor(text, pos);
        if (normalized == 0)
            return 0;

        std::size_t previous = 0;
        std::size_t current = 0;
        while (current < normalized)
        {
            previous = current;
            current += charLengthAt(text, current);
        }
        return previous;
    }

    std::size_t nextBoundary(const std::string& text, std::size_t pos)
    {
        const std::size_t normalized = normalizeCursor(text, pos);
        if (normalized >= text.size())
            return text.size();

        return std::min(text.size(), normalized + charLengthAt(text, normalized));
    }

    std::string convertCommitText(const wchar_t* text, std::size_t length, uint32_t codePage)
    {
        std::string result;
        if (!text || length == 0)
            return result;

        const UINT page = (codePage == 0) ? ::GetACP() : static_cast<UINT>(codePage);
        // UTF-8 与 GB18030 支持全部 Unicode，不存在“最佳拟合”；其余代码页
        // 关闭最佳拟合，避免把无法表示的生僻字静默替换成另一个汉字。
        const DWORD flags = (page == CP_UTF8 || page == 54936) ? 0 : WC_NO_BEST_FIT_CHARS;
        result.reserve(length * 2);

        for (std::size_t i = 0; i < length; ++i)
        {
            wchar_t ch = text[i];

            // 代理对属于非 BMP 字符，DBCS 游戏文本不可表示，成对跳过。
            if (ch >= 0xD800 && ch <= 0xDBFF)
            {
                if (i + 1 < length && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF)
                    ++i;
                continue;
            }
            if (ch >= 0xDC00 && ch <= 0xDFFF)
                continue;

            // 聊天输入为单行；换行/制表符等控制字符不能进入编辑缓冲。
            if (ch < 0x20 || ch == 0x7F)
                continue;
            // 与原版输入行为一致：花括号会触发文本颜色标签，不允许直接输入。
            if (ch == L'{' || ch == L'}')
                continue;

            char bytes[8] = {};
            BOOL usedDefault = FALSE;
            char defaultChar = '?';
            const int converted = ::WideCharToMultiByte(page, flags, &ch, 1,
                bytes, static_cast<int>(sizeof(bytes)), &defaultChar, &usedDefault);
            if (converted <= 0 || usedDefault)
                continue;

            result.append(bytes, static_cast<std::size_t>(converted));
        }

        return result;
    }

    std::size_t fitPrefixBytes(const std::string& bytes, std::size_t maxBytes)
    {
        std::size_t current = 0;
        while (current < bytes.size())
        {
            const std::size_t next = current + charLengthAt(bytes, current);
            if (next > maxBytes)
                break;
            current = next;
        }
        return current;
    }

    bool insertText(std::string& text, std::size_t& cursor, const std::string& bytes,
        std::size_t maxLength, const std::function<bool(const std::string&)>& fits)
    {
        if (bytes.empty() || text.size() >= maxLength)
        {
            cursor = normalizeCursor(text, cursor);
            return false;
        }

        cursor = normalizeCursor(text, cursor);
        std::size_t prefix = fitPrefixBytes(bytes, maxLength - text.size());
        while (prefix > 0)
        {
            std::string candidate;
            candidate.reserve(text.size() + prefix);
            candidate.append(text, 0, cursor);
            candidate.append(bytes, 0, prefix);
            candidate.append(text, cursor, std::string::npos);

            if (!fits || fits(candidate))
            {
                text.swap(candidate);
                cursor += prefix;
                return true;
            }

            prefix = previousBoundary(bytes, prefix);
        }
        return false;
    }

    editKeyResult evaluateEditKey(const std::string& text, std::size_t cursor, int key)
    {
        editKeyResult result;
        if (cursor > text.size())
            cursor = text.size();

        const std::size_t normalized = normalizeCursor(text, cursor);
        const bool insideChar = normalized != cursor;
        result.cursor = normalized;

        if (!insideChar)
        {
            const std::size_t previous = previousBoundary(text, cursor);
            const std::size_t next = nextBoundary(text, cursor);
            const bool previousIsWide = (cursor - previous) == 2;
            const bool nextIsWide = (next - cursor) == 2;

            switch (key)
            {
            case 0x4B: // KEYCODE_LEFT
                if (previousIsWide)
                {
                    result.cursor = previous;
                    result.handled = true;
                }
                return result;

            case 0x4D: // KEYCODE_RIGHT
                if (nextIsWide)
                {
                    result.cursor = next;
                    result.handled = true;
                }
                return result;

            case 0x0E: // Backspace 扫描码
            case 0x7F: // 已被 AsciiConvert 的 KEYCODE_ASCII_DEL
                if (previousIsWide)
                {
                    result.cursor = previous;
                    result.eraseStart = previous;
                    result.eraseCount = cursor - previous;
                    result.erase = true;
                    result.handled = true;
                }
                return result;

            case 0x53: // KEYCODE_DELETE
                if (nextIsWide)
                {
                    result.cursor = cursor;
                    result.eraseStart = cursor;
                    result.eraseCount = next - cursor;
                    result.erase = true;
                    result.handled = true;
                }
                return result;

            default:
                return result;
            }
        }

        // 光标异常落在双字节字符中间：先归到字符起点，不按字节拆字删除。
        switch (key)
        {
        case 0x4B: // Left
            result.cursor = normalized;
            result.handled = true;
            break;

        case 0x4D: // Right：越过当前字符
            result.cursor = nextBoundary(text, normalized);
            result.handled = true;
            break;

        case 0x0E: // Backspace
        case 0x7F:
        case 0x53: // Delete
            result.cursor = normalized;
            result.handled = true;
            break;

        default:
            break;
        }
        return result;
    }
}
