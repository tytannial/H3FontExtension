# 关于
H3CN是针对与英雄无敌3完全版的汉语字体扩展插件，插件源码基于对于英雄无敌3可执行文件3.2的逆向工程，该项目仅仅基于个人兴趣爱好，您可以在MIT协议约束内自由使用该源码，但商用必须注明出处。插件支持 GBK、Big5、EUC-KR、Shift-JIS 等多种双字节字符集，可通过配置切换以适配不同语言的游戏文本。

# 实现原理
替换掉了原本程序中绘制字体和计算词、行宽度的函数。按配置的字符集代码页解析双字节文本，使用系统字体（宋体、隶书等）实时渲染字形，支持阴影与抗锯齿。在支持 DirectWrite 的系统（Windows 7 及以上）上优先使用 DirectWrite 光栅化字形；DirectWrite 不可用（如 Windows XP）时自动回退到 GDI 取字。您可以使用多种注入工具注入该插件到游戏，推荐使用[HOMM3 HD](https://sites.google.com/site/heroes3hd/eng/download)。

# 功能
- 扩展游戏字体显示 ASCII 以外的双字节字符：预置 GBK 简体中文、Big5 繁体中文、EUC-KR 韩语、Shift-JIS 日语四种字符集，亦可使用操作系统默认 ANSI 字符集，通过配置切换。
- 支持绘制汉字阴影，使得原本的英雄无敌3 3.1中文版中汉字缺少的阴影得到实现。
- 动态计算消息框宽度，使得消息框能够根据游戏内实际显示的文本宽度进行扩展。原版3.1中文版中消息框被固定在了600宽度非常不美观。
- 允许自定义游戏中9种使用的字体对应的汉字字体。可以定义每种字体的宽高以及字符间距；系统字体名可写英文名或本地化中文名（如 `Microsoft YaHei` / `微软雅黑`）。
- 支持字体缺字回退链：主字体缺少某个字符时，按 `FallbackFonts` 顺序尝试系统回退字体（默认覆盖简繁中文/日文/韩文常见字体），缺字不再显示为空白。
- 兼容32位色图像模式。
- 兼容 [ERA](https://github.com/ethernidee/era) 文本扩展（EML）：颜色标签（命名色/十六进制/大小写不敏感、嵌套状态栈、原生 `{}` 金色高亮、`{~}` 关闭、RRGGBBAA 透明度、动态 `NameColor` 注册色）、align 对齐、`{~>...}` 内嵌 DEF 图片（block/mirror/valign/height/offset-y、透明 PNG 覆盖帧裁剪），并读取 `heroes3.ini` 的 `Era.Text.OldClosingBracketOpt`。仅在检测到 ERA 实际挂载后启用 ERA 兼容，普通原版/HD Mod 环境不进入该模式；同时处理 ERA 环境下的 Hook 时序与 wogcn 共存。
- 支持使用系统输入法（IME）输入中文/日文/韩文：覆盖聊天框，以及英雄名、存档名、多人玩家名、高分榜等所有 `textEntryWidget` 文本输入框。输入法候选窗会自动贴近当前输入框；提交的文本按 `CodePage` 转成游戏多字节编码写入控件缓冲。左/右移动、退格、Delete 均按完整的双字节字符处理，不会删掉半个汉字；聊天单条消息仍受游戏原版 `CHAT_LINE_LIMIT`（127 字节）限制。

# 配置

插件从 DLL 同目录读取 `H3CN.toml`：

- `[General].CodePage`：字符集代码页；`0` = 操作系统 ANSI 字符集（默认），`936`/`950`/`949`/`932` = GBK/Big5/EUC-KR/Shift-JIS；代码页不可用时回退系统 ANSI
- `[General].TextColor`：文本颜色功能开关（兼容 SoD_SP 彩色字体）
- `[General].DebugLog`：绘制诊断日志开关（默认关闭；开启后每秒汇总一次 `DrawText` 调用次数、平均耗时与每秒合计耗时，便于定位性能热点）
- `[General].ChatInput`：IME/多字节文本输入开关（默认 `true`）；设为 `false` 时完全不安装文本编辑 Hook，所有输入框保持原版行为
- `[TextColor]`：`{~ColorName}` 命名颜色表（大小写不敏感）
- `[MessageBox]`：弹出框宽度约束
- `[[Fonts]]`：游戏字体与系统字体的映射（宽高、边距、行距、阴影、原版 ASCII 等）；`ExtFont` 按 UTF-8 解析，支持英文名和本地化中文名；`Height` 是 em 字号，字形缓冲会自动加高到字体的完整行高（ascent + descent，如微软雅黑 `Height = 16` 时实际行高为 21，字形不再被裁剪），`MarginBottom` 仅作为额外底部空白；`PreloadCommon` 可选预渲染当前字符集常用字符，消除首次显示卡顿（默认关闭，代价是加载时间与内存）；`FallbackFonts` 是主字体缺字时的回退字体列表（未配置用默认链，`[]` 关闭）

# 中文/多字节文本输入

## 使用方式

1. 确认 `H3CN.toml` 的 `[General].CodePage` 与要输入的文字一致：简体中文填 `936`（GBK），繁体中文填 `950`，韩语填 `949`，日语填 `932`；`0` 表示使用系统 ANSI 代码页。
2. 在游戏主界面切换到中文输入法（Windows 的 `Win+空格`/`Ctrl+空格` 等由系统输入法设置决定），进入游戏后按 `Tab` 激活冒险地图聊天框（战斗、多人场景选择、交换界面中的聊天框同理）。
3. 按平时的方式输入拼音并选词，候选窗会出现在聊天输入框附近；上屏后的文字会先转成 `CodePage` 对应的字节串再进入游戏，随后按 Enter 发送。

文本输入支持简体中文、繁体中文、韩语、日语等多字节代码页，也支持系统 ANSI 代码页（`CodePage = 0`）。不要使用 UTF-8/Unicode 代码页（如 `65001`）：游戏的字形与聊天协议都按双字节字符集设计，UTF-8 不能直接被现有渲染链路正确解析。多字节编码中无法表示的字符（例如 GBK 下的 Emoji）会被忽略，而不是替换成 `?` 或错误汉字。

## 边界与兼容性

- 文本输入功能只对已适配的 `SoD Complete 3.2`（可执行文件入口点 RVA `0x21A884`，即 `Heroes3 HD.exe` / 3.2 主程序）安装。安装前会校验 `textEntryWidget::SetFocus`、`textEntryWidget::OnKeyPress`、`std::string::assign` 的入口字节；不匹配的版本只记录日志并跳过，不会把 Hook 写到错误函数上。
- 游戏原版聊天缓冲上限为 `127` 字节（实际可用 126 字节），GBK 汉字约 63 个；超出时按完整字符截断，不会留下半个汉字。
- 联机聊天发送的是当前代码页的原始字节。所有参与方需要相同代码页和本插件，否则收到的中文会显示为乱码；这是原版 `CChatMsg` 协议不做编码协商决定的，插件不会改变网络包格式。
- 本功能只接管输入法上屏与聊天编辑，不修改游戏字体渲染。若中文显示为方块，请先检查 `[Fonts]` 配置以及 `CodePage` 是否与系统输入法选出的字符一致。
- 关闭方式：将 `[General].ChatInput` 设为 `false` 并重启游戏。

# 开发兼容
插件基于C++20和Visual Studio 2022/2026进行开发，使用CMake构建，使用到了部分C++20的特性。源码中还有不少可以优化的地方，希望能够有高人指点进一步优化插件性能。源码请提交时使用UTF8进行编码。

Hook 安装前会对硬编码地址做入口字节校验；校验失败时按 IDA 风格签名在主模块可执行节中唯一匹配定位，仍失败则跳过对应 Hook 并记录日志，避免把 Hook 写到其它版本的不同函数上。

# 程序依赖

[NH3API](https://github.com/void2012/NH3API) 英雄无敌3程序内部数据结构 <br>
[Toml++](https://github.com/marzer/tomlplusplus) 配置文件读写 <br>

依赖由CMake统一管理（FetchContent固定版本），无需手动下载或解压。

# 构建

要求：Visual Studio 2022及以上（使用Visual Studio 17 2022/18 2026生成器）、CMake 3.24+，目标平台Win32（x86）。

```bat
:: 在线获取依赖（NH3API固定版本 + toml++ v3.4.0）
cmake --preset vs2026-x86
cmake --build --preset release

:: 复用本地NH3API源码（离线开发，路径见CMakePresets.json）
cmake --preset vs2026-x86-local
cmake --build --preset release-local
```

设置游戏目录后构建产物自动复制为 `BINKW32.DLL`/`BINKW32.PDB` 部署到游戏：

```bat
cmake --preset vs2026-x86 -DH3_PATH="D:/Games/HoMM3"
```

也可用 `-DFETCHCONTENT_SOURCE_DIR_NH3API=<路径>` 指向任意本地NH3API源码目录。

## Windows XP 兼容

默认构建产物兼容 Windows XP（SP3 x86）：通过 [VC-LTL](https://github.com/Chuyu-Team/VC-LTL5)（CRT 统一链接系统msvcrt.dll）与 [YY-Thunks](https://github.com/Chuyu-Team/YY-Thunks)（新SDK API的XP实现）实现，依赖由CMake自动下载并固定版本（VC-LTL v5.3.1、YY-Thunks v1.2.1）。

- 首次配置需联网下载依赖（约25MB）；离线或复用本地副本可指定 `-DH3CN_VC_LTL_DIR=<目录>` / `-DH3CN_YY_THUNKS_DIR=<目录>`
- 构建产物仅依赖 `KERNEL32/USER32/GDI32/msvcrt.dll`（与原始版本一致）；DirectWrite 通过运行时动态加载 `dwrite.dll` 使用，不增加导入表依赖，缺失时自动回退 GDI
- 如仅需现代系统构建可关闭：`-DH3CN_TARGET_XP=OFF`

# 待实现内容
1. 拥有图形界面的字体生成配置工具。
2. 最新 [ERA](https://github.com/ethernidee/era) 扩展的实机验证与细节补强（基础兼容已实现：环境隔离、Hook 时序、EML 颜色/对齐/内嵌 DEF 图片）。
3. 兼容GOG的4.0原始可执行文件，该可执行文件重新进行过编译，需要重新适配。
