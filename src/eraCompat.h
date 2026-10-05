//===----------------------------------------------------------------------===//
// ERA 共存适配：运行环境判定、测量 Hook 时序、wogcn 宽度恢复与 Hook 覆盖检测
//
// 旧版 ERA（3.9.x）的 Rainbow 使用独立的 ApiJack/PatchForge Hook 引擎，
// 不注册到 patcher_x86 全局树，且其文本 Hook 安装时机（OnAfterWoG）晚于本插件
// （BinkW32 代理，进程启动早期），会直接覆盖同址的 patcher_x86 跳转。
// 仅 ERA 环境启用上述适配，原版 / HD Mod 的安装时序完全不变。
//===----------------------------------------------------------------------===//

#pragma once

#include "H3FontExtension.h"

namespace H3FontExtension
{
    /** @brief ERA / WoG 游戏入口点（h3era.exe / h3era HD.exe，SoD 3.2 基座 + WoG 扩展） */
    constexpr uint32_t EraGameEntryPoint = 0x301000;

    /** @brief 运行环境类型 */
    enum class gameEnvironment : uint8_t
    {
        original = 0, ///< 原版 / HD Mod（测量 Hook 启动即安装，保持原版时序）
        era = 1       ///< ERA / WoG（测量 Hook 延迟到首绘，抢占 ERA Rainbow 链外层）
    };

    /**
     * @brief 初始化运行环境与 patcher 实例（init 获取 Patcher 后调用）
     *
     * 按 PE 入口点判定环境并记录日志；ERA 模块可能晚于本插件加载，
     * 运行期由 onDirectDrawInitEraCompat / ensureEraCompatibility 复核。
     */
    void initEraCompat(PatcherInstance* instance, uint32_t gameEntryPoint);

    /** @brief 当前是否为 ERA 环境 */
    bool isEraEnvironment();

    /** @brief 安装 ERA 不会覆盖的 3 个文本 Hook（DrawText/单字符宽度/字符串总宽度） */
    void installImmediateTextHooks();

    /**
     * @brief 采集 Hook 首字节与 wogcn 对话框宽度补丁快照（Hook 安装后调用一次）
     *
     * 供运行期覆盖检测（detectHookOverwrites）与宽度恢复（restoreDynamicDialogWidth）比对。
     */
    void captureEraCompatSnapshots();

    /**
     * @brief 安装与 ERA Rainbow 重叠的 6 个测量 Hook（幂等）
     *
     * 原版在 init 中调用（保持启动时序）；ERA 由 ensureEraCompatibility
     * 在首次文本绘制时调用（位于 ERA Hook 链外层，测量结果不被 ERA 接管）。
     * @return 本次调用是否实际执行了安装
     */
    bool installMeasureHooks();

    /** @brief DDraw 初始化后调用：复核环境并检测 Hook 覆盖（原版空操作） */
    void onDirectDrawInitEraCompat();

    /**
     * @brief ERA 共存适配入口（首次文本绘制时调用）
     *
     * 原版空操作；ERA 环境执行：运行期环境复核、测量 Hook 安装、
     * wogcn 对话框宽度恢复、Hook 覆盖检测。
     */
    void ensureEraCompatibility();

} // namespace H3FontExtension
