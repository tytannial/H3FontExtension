//===----------------------------------------------------------------------===//
// PNG 覆盖帧透明度裁剪（与 ERA TPremultipliedRawImage32.AutoCrop 一致）
//===----------------------------------------------------------------------===//

#pragma once

namespace H3FontExtension
{
    /**
     * @brief 计算 PNG 中非透明像素的包围矩形（透明边缘裁剪）
     *
     * 与 ERA 的 AutoCrop 语义一致：逐行/逐列去掉 alpha == 0 的边缘像素。
     * 优先使用系统 WIC（Vista+，动态加载；XP 上不可用时返回 false）。
     *
     * @param path    PNG 完整路径
     * @param width   PNG 宽度（IHDR）
     * @param height  PNG 高度（IHDR）
     * @param cropX   [out] 裁剪矩形左边界
     * @param cropY   [out] 裁剪矩形上边界
     * @param cropW   [out] 裁剪矩形宽度（图像全透明时为 0）
     * @param cropH   [out] 裁剪矩形高度（图像全透明时为 0）
     * @return 是否成功解码并扫描（false 时调用方应回退为整图）
     */
    bool computePngAlphaCrop(const wchar_t* path, int width, int height,
        int& cropX, int& cropY, int& cropW, int& cropH);
}
