//===----------------------------------------------------------------------===//
// 中文聊天输入：游戏内 Hook 与窗口子类化入口
//===----------------------------------------------------------------------===//

#pragma once

#include "H3FontExtension.h"

namespace H3FontExtension::chatInput
{
    /**
     * @brief 安装聊天编辑 Hook（textEntryWidget::SetFocus / OnKeyPress）
     *
     * enabled=false 或目标版本函数入口不匹配时不做任何修改，游戏保持原版行为。
     * 窗口子类化需等到游戏窗口创建后由 attachToGameWindow 完成。
     */
    void initializeGameInput(PatcherInstance* instance, bool enabled);

    /** @brief 查找游戏主窗口并挂接 IME 消息子类（可重复调用） */
    void attachToGameWindow();
}
