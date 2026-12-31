//===----------------------------------------------------------------------===//
// Hook 地址解析实现（PE 可执行节扫描）
//===----------------------------------------------------------------------===//

#include "hookResolver.h"

#include "log.h"

#include <Windows.h>
#include <cstdint>
#include <cstring>
#include <vector>

namespace H3FontExtension
{
    namespace
    {
        struct patternByte
        {
            uint8_t value = 0;
            uint8_t mask = 0;
        };

        uint8_t hexValue(char c)
        {
            if (c >= '0' && c <= '9')
                return static_cast<uint8_t>(c - '0');
            if (c >= 'a' && c <= 'f')
                return static_cast<uint8_t>(c - 'a' + 10);
            if (c >= 'A' && c <= 'F')
                return static_cast<uint8_t>(c - 'A' + 10);
            return 0xFF;
        }

        bool parseSignature(const char* signature, std::vector<patternByte>& pattern)
        {
            pattern.clear();
            if (!signature)
                return false;

            const char* p = signature;
            while (*p)
            {
                while (*p == ' ' || *p == '\t')
                    ++p;
                if (!*p)
                    break;

                const char* start = p;
                while (*p && *p != ' ' && *p != '\t')
                    ++p;
                const std::size_t length = static_cast<std::size_t>(p - start);
                if (length == 0 || length > 2)
                    return false;

                if (length == 1 && start[0] == '?')
                {
                    pattern.push_back(patternByte{}); // IDA 风格：单个 '?' = 整字节通配
                    continue;
                }

                patternByte value;
                value.mask = 0;
                for (std::size_t i = 0; i < 2; ++i)
                {
                    // 单字符 token（如 "5"）左侧补 0
                    const char c = (length == 1) ? ((i == 0) ? '0' : start[0]) : start[i];
                    const uint8_t digit = (c == '?') ? 0 : hexValue(c);
                    if (digit == 0xFF)
                        return false;
                    value.value <<= 4;
                    value.mask <<= 4;
                    if (c != '?')
                    {
                        value.value |= digit;
                        value.mask |= 0x0F;
                    }
                }
                pattern.push_back(value);
            }
            return !pattern.empty();
        }

        bool matchesAt(const uint8_t* data, const std::vector<patternByte>& pattern)
        {
            for (std::size_t i = 0; i < pattern.size(); ++i)
            {
                if ((data[i] & pattern[i].mask) != (pattern[i].value & pattern[i].mask))
                    return false;
            }
            return true;
        }

        struct mainImage
        {
            const uint8_t* base = nullptr;
            uintptr_t begin = 0;
            uintptr_t end = 0;
        };

        bool getMainImage(mainImage& image)
        {
            const auto* base = reinterpret_cast<const uint8_t*>(::GetModuleHandleW(nullptr));
            if (!base)
                return false;
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE)
                return false;
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE)
                return false;

            image.base = base;
            image.begin = reinterpret_cast<uintptr_t>(base);
            image.end = image.begin + nt->OptionalHeader.SizeOfImage;
            return true;
        }

        bool isInImage(const mainImage& image, uintptr_t address, std::size_t size)
        {
            return address >= image.begin && address + size <= image.end;
        }
    }

    uintptr_t resolveBySignature(const char* name, uintptr_t preferred, const char* signature)
    {
        std::vector<patternByte> pattern;
        if (!parseSignature(signature, pattern))
        {
            logError("Hook 地址解析：%s 的签名格式无效", name ? name : "(unknown)");
            return 0;
        }

        mainImage image;
        if (!getMainImage(image))
        {
            logError("Hook 地址解析：无法读取主模块 PE 头（%s）", name ? name : "(unknown)");
            return 0;
        }

        // 1. 已知硬编码地址优先：入口字节匹配就直接使用
        if (preferred != 0 && isInImage(image, preferred, pattern.size())
            && matchesAt(reinterpret_cast<const uint8_t*>(preferred), pattern))
            return preferred;

        // 2. 扫描主模块可执行节，要求签名唯一
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image.base);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(image.base + dos->e_lfanew);
        const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);

        uintptr_t matched = 0;
        unsigned int matchCount = 0;
        for (unsigned int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
        {
            if ((section->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0)
                continue;

            const uintptr_t sectionStart = image.begin + section->VirtualAddress;
            std::size_t sectionSize = section->Misc.VirtualSize;
            if (sectionSize == 0)
                sectionSize = section->SizeOfRawData;
            if (sectionSize < pattern.size() || sectionStart + sectionSize > image.end)
                continue;

            const uint8_t* const data = reinterpret_cast<const uint8_t*>(sectionStart);
            const std::size_t lastStart = sectionSize - pattern.size();
            for (std::size_t offset = 0; offset <= lastStart; ++offset)
            {
                if ((data[offset] & pattern[0].mask) != (pattern[0].value & pattern[0].mask))
                    continue;
                if (!matchesAt(data + offset, pattern))
                    continue;

                matched = sectionStart + offset;
                if (++matchCount > 1)
                    break;
            }
            if (matchCount > 1)
                break;
        }

        if (matchCount == 1)
        {
            logInfo("Hook 地址解析：%s 硬编码地址 0x%08X 校验失败，签名唯一定位到 0x%08X",
                name ? name : "(unknown)", static_cast<unsigned>(preferred),
                static_cast<unsigned>(matched));
            return matched;
        }

        if (matchCount > 1)
            logError("Hook 地址解析：%s 的签名命中多处，无法安全定位，已跳过",
                name ? name : "(unknown)");
        else
            logError("Hook 地址解析：%s 的硬编码地址 0x%08X 校验失败且签名未命中，已跳过",
                name ? name : "(unknown)", static_cast<unsigned>(preferred));
        return 0;
    }
}
