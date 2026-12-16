# 关于
H3CN是针对与英雄无敌3完全版的汉语字体扩展插件，插件源码基于对于英雄无敌3可执行文件3.2的逆向工程，该项目仅仅基于个人兴趣爱好，您可以在MIT协议约束内自由使用该源码，但商用必须注明出处。插件支持 GBK、Big5、EUC-KR、Shift-JIS 等多种双字节字符集，可通过配置切换以适配不同语言的游戏文本。

# 实现原理
替换掉了原本程序中绘制字体和计算词、行宽度的函数。按配置的字符集代码页解析双字节文本，使用系统字体（宋体、隶书等）实时渲染字形，支持阴影与抗锯齿。在支持 DirectWrite 的系统（Windows 7 及以上）上优先使用 DirectWrite 光栅化字形；DirectWrite 不可用（如 Windows XP）时自动回退到 GDI 取字。您可以使用多种注入工具注入该插件到游戏，推荐使用[HOMM3 HD](https://sites.google.com/site/heroes3hd/eng/download)。

# 功能
- 扩展游戏字体显示 ASCII 以外的双字节字符：预置 GBK 简体中文、Big5 繁体中文、EUC-KR 韩语、Shift-JIS 日语四种字符集，亦可使用操作系统默认 ANSI 字符集，通过配置切换。
- 支持绘制汉字阴影，使得原本的英雄无敌3 3.1中文版中汉字缺少的阴影得到实现。
- 动态计算消息框宽度，使得消息框能够根据游戏内实际显示的文本宽度进行扩展。原版3.1中文版中消息框被固定在了600宽度非常不美观。
- 允许自定义游戏中9种使用的字体对应的汉字字体。可以定义每种字体的宽高以及字符间距；系统字体名可写英文名或本地化中文名（如 `Microsoft YaHei` / `微软雅黑`）。
- 兼容32位色图像模式。
- 兼容 [ERA](https://github.com/ethernidee/era) 文本扩展（EML）：颜色标签（命名色/十六进制/大小写不敏感、嵌套状态栈、原生 `{}` 金色高亮、`{~}` 关闭、RRGGBBAA 透明度、动态 `NameColor` 注册色）、align 对齐、`{~>...}` 内嵌 DEF 图片（block/mirror/valign/height/offset-y、透明 PNG 覆盖帧裁剪），并读取 `heroes3.ini` 的 `Era.Text.OldClosingBracketOpt`。仅在检测到 ERA 实际挂载后启用 ERA 兼容，普通原版/HD Mod 环境不进入该模式；同时处理 ERA 环境下的 Hook 时序与 wogcn 共存。

# 配置

插件从 DLL 同目录读取 `H3CN.toml`：

- `[General].CodePage`：字符集代码页；`0` = 操作系统 ANSI 字符集（默认），`936`/`950`/`949`/`932` = GBK/Big5/EUC-KR/Shift-JIS；代码页不可用时回退系统 ANSI
- `[General].TextColor`：文本颜色功能开关（兼容 SoD_SP 彩色字体）
- `[General].DebugLog`：绘制诊断日志开关（默认关闭）
- `[TextColor]`：`{~ColorName}` 命名颜色表（大小写不敏感）
- `[MessageBox]`：弹出框宽度约束
- `[[Fonts]]`：游戏字体与系统字体的映射（宽高、边距、行距、阴影、原版 ASCII 等）；`ExtFont` 按 UTF-8 解析，支持英文名和本地化中文名；`Height` 是 em 字号，字形缓冲会自动加高到字体的完整行高（ascent + descent，如微软雅黑 `Height = 16` 时实际行高为 21，字形不再被裁剪），`MarginBottom` 仅作为额外底部空白；`PreloadCommon` 可选预渲染当前字符集常用字符，消除首次显示卡顿（默认关闭，代价是加载时间与内存）

# 开发兼容
插件基于C++20和Visual Studio 2022/2026进行开发，使用CMake构建，使用到了部分C++20的特性。源码中还有不少可以优化的地方，希望能够有高人指点进一步优化插件性能。源码请提交时使用UTF8进行编码。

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
