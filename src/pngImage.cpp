//===----------------------------------------------------------------------===//
// PNG 透明度裁剪：通过系统 WIC 解码 PNG 并计算 AutoCrop 包围矩形
//===----------------------------------------------------------------------===//

#include "pngImage.h"

#include <Windows.h>
#include <initguid.h>
#include <wincodec.h>

#include <cstdint>
#include <cstdlib>
#include <new>

namespace H3FontExtension
{
    namespace
    {
        /** @brief 动态获取的 COM 入口（避免给 DLL 增加 ole32 静态依赖） */
        using coCreateInstanceFn = HRESULT(STDAPICALLTYPE*)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);
        using coInitializeExFn = HRESULT(STDAPICALLTYPE*)(LPVOID, DWORD);
        using coUninitializeFn = void(STDAPICALLTYPE*)();

        struct comApi
        {
            coCreateInstanceFn createInstance = nullptr;
            coInitializeExFn initializeEx = nullptr;
            coUninitializeFn uninitialize = nullptr;

            bool load()
            {
                HMODULE ole = ::GetModuleHandleW(L"ole32.dll");
                if (!ole)
                    ole = ::LoadLibraryW(L"ole32.dll");
                if (!ole)
                    return false;

                createInstance = reinterpret_cast<coCreateInstanceFn>(
                    reinterpret_cast<void*>(::GetProcAddress(ole, "CoCreateInstance")));
                initializeEx = reinterpret_cast<coInitializeExFn>(
                    reinterpret_cast<void*>(::GetProcAddress(ole, "CoInitializeEx")));
                uninitialize = reinterpret_cast<coUninitializeFn>(
                    reinterpret_cast<void*>(::GetProcAddress(ole, "CoUninitialize")));
                return createInstance != nullptr;
            }
        };

        /** @brief IWICImagingFactory 的 IID（wincodec.h 未用 INITGUID 定义该接口 IID） */
        constexpr IID kIidWicImagingFactory = {
            0xec5ec8a9u, 0xc395, 0x4314, { 0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70 }
        };

        const comApi& getComApi()
        {
            static const comApi api = []()
            {
                comApi result;
                result.load();
                return result;
            }();
            return api;
        }

        template<typename T>
        void safeRelease(T*& ptr)
        {
            if (ptr)
            {
                ptr->Release();
                ptr = nullptr;
            }
        }
    }

    bool computePngAlphaCrop(const wchar_t* path, int width, int height,
        int& cropX, int& cropY, int& cropW, int& cropH)
    {
        cropX = 0;
        cropY = 0;
        cropW = width;
        cropH = height;

        if (!path || width <= 0 || height <= 0)
            return false;

        // 防止异常尺寸图片耗尽内存
        const uint64_t pixelCount = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
        if (pixelCount > (64ull * 1024ull * 1024ull))
            return false;

        const comApi& com = getComApi();
        if (!com.createInstance)
            return false;

        bool comInitialized = false;
        if (com.initializeEx)
        {
            const HRESULT initHr = com.initializeEx(nullptr, COINIT_APARTMENTTHREADED);
            comInitialized = (initHr == S_OK || initHr == S_FALSE);
        }

        IWICImagingFactory* factory = nullptr;
        IWICBitmapDecoder* decoder = nullptr;
        IWICBitmapFrameDecode* frame = nullptr;
        IWICFormatConverter* converter = nullptr;
        uint8_t* pixels = nullptr;
        bool result = false;

        const HRESULT createHr = com.createInstance(CLSID_WICImagingFactory, nullptr,
            CLSCTX_INPROC_SERVER, kIidWicImagingFactory, reinterpret_cast<LPVOID*>(&factory));
        if (SUCCEEDED(createHr) && factory)
        {
            HRESULT hr = factory->CreateDecoderFromFilename(path, nullptr, GENERIC_READ,
                WICDecodeMetadataCacheOnLoad, &decoder);
            if (SUCCEEDED(hr) && decoder)
                hr = decoder->GetFrame(0, &frame);
            if (SUCCEEDED(hr) && frame)
                hr = factory->CreateFormatConverter(&converter);
            if (SUCCEEDED(hr) && converter)
                hr = converter->Initialize(frame, GUID_WICPixelFormat32bppBGRA,
                    WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);

            if (SUCCEEDED(hr) && converter)
            {
                const UINT stride = static_cast<UINT>(width) * 4u;
                const std::size_t size = static_cast<std::size_t>(pixelCount) * 4u;
                pixels = new (std::nothrow) uint8_t[size];
                if (pixels)
                {
                    hr = converter->CopyPixels(nullptr, stride, static_cast<UINT>(size), pixels);
                    if (SUCCEEDED(hr))
                    {
                        int minX = width;
                        int minY = height;
                        int maxX = -1;
                        int maxY = -1;
                        for (int y = 0; y < height; ++y)
                        {
                            const uint8_t* row = pixels + static_cast<std::size_t>(y) * stride;
                            for (int x = 0; x < width; ++x)
                            {
                                if (row[x * 4 + 3] != 0)
                                {
                                    if (x < minX) minX = x;
                                    if (x > maxX) maxX = x;
                                    if (y < minY) minY = y;
                                    if (y > maxY) maxY = y;
                                }
                            }
                        }

                        if (maxX >= minX && maxY >= minY)
                        {
                            cropX = minX;
                            cropY = minY;
                            cropW = maxX - minX + 1;
                            cropH = maxY - minY + 1;
                        }
                        else
                        {
                            cropX = cropY = cropW = cropH = 0;
                        }
                        result = true;
                    }
                }
            }
        }

        delete[] pixels;
        safeRelease(converter);
        safeRelease(frame);
        safeRelease(decoder);
        safeRelease(factory);

        if (comInitialized && com.uninitialize)
            com.uninitialize();
        return result;
    }
}
