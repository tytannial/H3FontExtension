//===----------------------------------------------------------------------===//
// ERA 共存适配：ERA 挂载检测、测量 Hook 重装、wogcn 宽度恢复与 Hook 覆盖检测
//
// 旧版 ERA（3.9.x）的 Rainbow 使用独立的 ApiJack/PatchForge Hook 引擎，
// 不注册到 patcher_x86 全局树，且其文本 Hook 安装时机（OnAfterWoG）晚于本插件
// （BinkW32 代理，进程启动早期），会直接覆盖同址的 patcher_x86 跳转。
// 本插件初始始终按原版时序安装全部 Hook；只有在检测到 ERA 模块已加载且其
// 文本 Hook 已实际覆盖本插件入口（即 ERA 已挂载）后，才激活 ERA 兼容并重装
// 测量 Hook。原版 / HD Mod 环境不会进入兼容模式。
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

    /** @brief 登记游戏目录（用于读取 heroes3.ini 的 ERA 文本配置） */
    void setEraGameDir(const wchar_t* gameDir);

    /** @brief ERA Text.OldClosingBracketOpt（默认 false） */
    bool isEraOldClosingBracketOpt();

    /**
     * @brief 是否仍需检测 ERA 挂载
     *
     * 仅 ERA 候选进程（ERA 入口点或已加载 era 模块）且尚未检测到挂载时为 true。
     * 普通环境在初始化后即为 false，绘制热路径只做一次布尔判断，不进入兼容逻辑。
     */
    extern bool gEraCompatPending;

    /** @brief 安装 ERA 不会覆盖的 3 个文本 Hook（DrawText/单字符宽度/字符串总宽度） */
    void installImmediateTextHooks();

    /**
     * @brief 解析 9 个文本 Hook 的地址（硬编码校验，失败时唯一签名扫描）
     * @return 全部地址可用返回 true；任一失败返回 false，调用方应跳过文本 Hook 安装
     */
    bool resolveTextHookAddresses();

    /**
     * @brief 采集 Hook 首字节与 wogcn 对话框宽度补丁快照（Hook 安装后调用一次）
     *
     * 供运行期覆盖检测（detectHookOverwrites）与宽度恢复（restoreDynamicDialogWidth）比对。
     */
    void captureEraCompatSnapshots();

    /**
     * @brief 按原版时序安装 6 个测量 Hook（初始化时调用一次）
     *
     * 若稍后检测到 ERA 挂载并覆盖了这些入口，ensureEraCompatibility()
     * 会在 ERA Hook 链外层重装。
     * @return 本次调用是否实际执行了安装
     */
    bool installMeasureHooks();

    /** @brief DDraw 初始化后调用：尝试检测 ERA 挂载，原版环境为空操作 */
    void onDirectDrawInitEraCompat();

    /**
     * @brief 尝试检测 ERA 挂载并激活兼容（文本绘制时调用）
     *
     * 未决候选进程会检查 era 模块与 6 个测量 Hook 是否已被 ERA 覆盖；
     * 确认挂载后才重装测量 Hook、恢复 wogcn 对话框宽度并清理覆盖日志。
     * 非 ERA 环境不会调用（调用方以 gEraCompatPending 门控）。
     */
    void ensureEraCompatibility();

} // namespace H3FontExtension
