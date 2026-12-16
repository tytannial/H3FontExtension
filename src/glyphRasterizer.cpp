//===----------------------------------------------------------------------===//
// 字形光栅化后端工厂
//
// 运行时按平台能力选择实现：DirectWrite（Windows 7+）优先，GDI 兜底（XP）。
//===----------------------------------------------------------------------===//

#include "glyphRasterizer.h"

#include <Windows.h>

namespace H3FontExtension
{
    bool utf8ToWideString(const char* utf8, std::wstring& out)
    {
        out.clear();
        if (!utf8 || !*utf8)
            return false;

        const int length = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            utf8, -1, nullptr, 0);
        if (length <= 0)
            return false;

        out.resize(static_cast<std::size_t>(length));
        if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1,
            out.data(), length) != length)
        {
            out.clear();
            return false;
        }
        out.pop_back(); // 去掉 MultiByteToWideChar 写入的结尾 NUL
        return true;
    }

    std::unique_ptr<iGlyphRasterizer> createGlyphRasterizer()
    {
        // Windows 7 及以上：优先 DirectWrite（dwrite.dll 动态加载，无导入表依赖）
        if (auto dwrite = createDWriteGlyphRasterizer())
            return dwrite;

        // Windows XP：GDI 路径
        return createGdiGlyphRasterizer();
    }

} // namespace H3FontExtension
