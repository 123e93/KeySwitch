# KeySwitch

KeySwitch 用一个 Direct2D 绘制的胶囊形覆盖层，替换 Windows 自带的输入法切换界面（`Shell_InputSwitchTopLevelWindow`，也就是 `Win+空格` 或点击任务栏输入法指示器时弹出的那个面板）。



![KeySwitch 覆盖层](docs/preview.png)

程序只有一个可执行文件。运行后会把 `KeySwitch.dll` 注入到 `explorer.exe` 中，不需要服务、驱动或安装程序。启用期间系统自带面板会被隐藏；卸载 DLL 后原来的界面立即恢复。

## 功能



* **展开快**：所有文字排版在加载时一次建好并缓存，注入阶段预先初始化 Direct2D/DirectWrite 和分层窗口路径，首帧通常几毫秒内就能生成。展开动画为 90 毫秒。

* **按住 Win 连点空格循环切换、即时预览**：按住 `Win` 不动，反复点按 `空格`（按下再松开、再按）：每次按下时选中高亮立即滑到下一个输入法（乐观预览），真正的切换在随后约 0.1 秒内由后台异步完成，不阻塞界面绘制；点得再快也会排队依次切换。松开 `Win` 立即收起覆盖层。按其他任意键会关闭覆盖层，并把该按键照常传给当前窗口。

* **一键图形界面**：不带参数运行 `KeySwitch.exe` 会打开一个小窗口，里面有「注入覆盖层」和「恢复系统界面」两个按钮和实时状态指示；同样的功能也保留命令行参数。

* **状态实时**：当前输入法通过 `IInputSwitchControl::GetCurrentProfile` 读取，列表来自 TSF 的 `EnumProfiles`，与系统里为当前用户启用的输入法和键盘布局一致。

* **界面风格**：跟随系统浅色 / 深色主题，强调色取自 DWM 的主题色，支持每显示器 DPI，全部用圆角图形直接绘制，不使用系统 WinUI/XAML 控件。

* **点击切换**：点击任意一项可直接切换到该输入法，不必只靠循环。

* **体积小、依赖少**：DLL 和 EXE 均不依赖 VC 运行库；在 explorer 进程内不注册 COM 回调（在 explorer 中调用 `SetCallback` 会导致 `InputSwitch.dll` 崩溃，因此改为轮询状态）。

## 系统要求



* Windows 10 或 Windows 11，x64。

* 系统里至少安装了一个 TSF 输入法或键盘布局。

* `KeySwitch.exe` 与 explorer 进程需处于相同的完整性级别（普通登录会话下直接运行即可；如果 explorer 以管理员身份运行，`KeySwitch.exe` 也需以管理员身份启动）。

## 使用方法



```
KeySwitch.exe             打开图形界面：一键注入 / 一键恢复，并显示当前状态
KeySwitch.exe --inject    命令行直接注入 explorer.exe 并启用覆盖层
KeySwitch.exe --status    查看是否已启用（以及版本号）
KeySwitch.exe --preview   预览覆盖层约 1.6 秒
KeySwitch.exe --remove    卸载 DLL，恢复系统自带的输入法面板
KeySwitch.exe --help      显示帮助
```

启用的具体步骤：找到拥有任务栏的 `explorer.exe`，把 `KeySwitch.dll` 写到 `%LOCALAPPDATA%\KeySwitch\`，用 `CreateRemoteThread` + `LoadLibraryW` 注入并等待宿主响应。图形界面按钮执行的也是同一套操作。

启用后的操作：



| 操作                   | 效果                                                                                                   |
| -------------------- | ---------------------------------------------------------------------------------------------------- |
| 按住 `Win` 点按 `空格`     | 打开覆盖层并切换到下一个输入法；继续按住 `Win` 反复点按 `空格`（松开再按）即可继续往后切，每次按下高亮立即滑到下一项，约 0.1 秒后真正的切换得到确认。只支持向前循环（到末尾回到第一项）。 |
| 松开 `Win`             | 立即收起覆盖层（仍在进行的切换会在后台悄悄完成）。                                                                            |
| 点击某一项                | 直接切换到该输入法并关闭                                                                                         |
| 右键点击覆盖层              | 关闭覆盖层                                                                                                |
| 按其他任意键               | 关闭覆盖层，按键继续传给当前窗口                                                                                     |
| 通过任务栏指示器打开后约 5 秒内无操作 | 覆盖层自动淡出                                                                                              |

说明：



* 覆盖层显示在鼠标所在的那块显示器上，位于任务栏上方居中。

* 程序没有自启动项；需要开机启动的话，在 `shell:startup` 里放一个快捷方式即可。

* 如果 `explorer.exe` 重启，KeySwitch 会随它一起卸载，重新运行 `KeySwitch.exe` 即可再次启用。

* 如果注入失败并提示错误 5，请以管理员身份运行 `KeySwitch.exe`。

* 运行时的 DLL 副本写在 `%LOCALAPPDATA%\KeySwitch\KeySwitch.dll`，日志写在 `%LOCALAPPDATA%\KeySwitch\KeySwitch.log`（每次注入时清空，记录初始化、显示 / 隐藏、点击、模拟切换步骤、开头几帧的耗时和失败信息）。行为不符合预期时先看这个日志。

## 构建

需要 [Zig](https://ziglang.org/)（DLL 和 EXE 都用 `zig c++` 编译，不需要 MSVC 或 Windows SDK）。



```
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
# 也可以手动指定编译器路径：
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1 -Zig C:\path\to\zig.exe
```

`build.ps1` 分三步：



1. 编译 `src/overlay.cpp` 和 `src/render.cpp`，生成 `build/KeySwitch.dll`。

2. 把 DLL 嵌入自动生成的 `src/dll_blob.inc`。

3. 编译 `src/injector.cpp`（包含内嵌的 DLL 数据），生成单文件 `build/KeySwitch.exe`。

DLL 只链接系统库：`msctf`、`d2d1`、`dwrite`、`windowscodecs`、`ole32`、`oleaut32`、`user32`、`gdi32`、`advapi32`、`shell32`、`shlwapi`、`dwmapi`、`shcore`、`winmm`、`uuid`。

## 项目结构



```
build.ps1            构建脚本（Zig，输出单文件）
src/protocol.h       共享常量：窗口类名、窗口消息、CLSID、版本号
src/render.h/.cpp    Direct2D + DirectWrite + WIC 胶囊渲染器（布局缓存、动画帧、UpdateLayeredWindow）
src/overlay.cpp      注入的 DLL：宿主线程、监控系统面板的 WinEvent 钩子、
                     TSF 输入法枚举、IInputSwitchControl 轮询、键盘钩子、
                     异步切换/循环状态机、鼠标命中测试
src/injector.cpp     KeySwitch.exe：GDI+ 图形界面（注入 / 恢复按钮、状态指示）、
                     内嵌 DLL 写入 %LOCALAPPDATA%、远程线程注入 explorer.exe、命令行参数
src/dll_blob.inc     自动生成的内嵌 DLL 数据（不要手动修改）
docs/preview.png     覆盖层截图
```

## 工作原理



1. `KeySwitch.exe` 找到 `explorer.exe`，把内嵌的 DLL 写到 `%LOCALAPPDATA%\KeySwitch\KeySwitch.dll`，再用 `CreateRemoteThread` + `LoadLibraryW` 注入。

2. DLL 在 `DLL_PROCESS_ATTACH` 时启动宿主线程。该线程创建一个仅消息窗口（`KeySwitchHost`）用来接收状态 / 卸载 / 预览消息，以及一个分层、置顶、不抢焦点的弹出窗口（`KeySwitchOverlay`）用来显示胶囊。

3. 列表通过 TSF 的 `ITfInputProcessorProfileMgr::EnumProfiles` 枚举，只保留已启用的键盘类 TIP 和键盘布局。键盘布局的显示名读自 `HKLM\SYSTEM\CurrentControlSet\Control\Keyboard Layouts\<hkl>` 的 `Layout Text`；TIP 的显示名来自 `GetLanguageProfileDescription`。

4. 用 `SetWinEventHook` 监听系统面板（类名 `Shell_InputSwitchTopLevelWindow`）的 `EVENT_OBJECT_SHOW`。它一出现就被隐藏，改为显示自定义覆盖层。`Win+空格`、任务栏指示器和托盘图标这三条触发路径都走这里。

5. 当前输入法通过轮询 `IInputSwitchControl::GetCurrentProfile` 获取（覆盖层打开时约 30 毫秒一次，其余时间约 150 毫秒一次）。不使用 `SetCallback`：在 `explorer.exe` 里调用它会在 `InputSwitch.dll` 中触发访问冲突。

6. 切换校验：`ActivateProfile` / `ActivateInputProfile` 在当前版本上返回成功但不起作用，所以点击切换和空格循环都通过 `SendInput` 分三步发送 `Win+空格`（按下 `Win`、`Space`、抬起 `Win`），每步之间留短暂停顿，因为 shell 在处理 `Space` 按键时会检查修饰键状态。点击切换是同步执行的（期间界面会卡住整个切换过程）；空格循环则把三步交给消息循环分阶段推进，发送期间界面继续按正常帧率渲染。

7. `WH_KEYBOARD_LL` 钩子跟踪 `Win` 和 `空格`。按住 `Win` 时，每一次独立的 `空格` 按下（连同抬起）都会被钩子吞掉，避免系统再处理一遍。Tick 立刻把高亮向后移一项（乐观预览），并启动异步切换：`Win` 按下、`Space`、`Win` 抬起三步由消息循环分阶段发送（间隔 45 毫秒和 40 毫秒），发送期间界面继续按正常帧率渲染。从 `Win` 抬起 30 毫秒后开始轮询校验，当前输入法与目标一致即算完成，最多重试 3 次，失败时高亮弹回真实输入法；切换进行中再次点按空格会排队，依次处理。松开 `Win` 立即触发收起，若此时还有切换正在进行，窗口会保持隐藏状态等它完成后再真正销毁。按其他任意键会关闭覆盖层并照常放行。

8. 渲染使用 Direct2D 画到 WIC 位图，每帧复制到 DIB 后用 `UpdateLayeredWindow` 呈现。每一项的 DirectWrite 文本布局在 `ComputeLayout` 中创建一次，之后每帧复用。

## 已知限制



* 程序没有代码签名，首次运行时 SmartScreen 可能会提示。

* 没有自启动项；需要开机启动的话，可以在 `shell:startup` 里放一个快捷方式。

* 只能向前循环（到末尾后回到第一项），点击切换和空格循环都是如此；这一点与系统热键行为一致。

* 没有调用未公开的激活接口（`ActivateProfile` / `ActivateInputProfile` 在当前版本上返回成功但不起作用），切换本身靠模拟 `Win+空格` 完成。

* 系统面板是通过在其出现时调用 `ShowWindow(SW_HIDE)` 隐藏的；在很慢的机器上可能闪现一帧。

* DLL 加载期间键盘钩子是全局的。它只在覆盖层打开或按住 `Win` 循环切换时吞掉 `空格`，其余按键一律放行。

* 用 `SendInput` 模拟的切换与物理 `Win+空格` 走同一条 shell 热键路径，某些拦截 `Win+空格` 的第三方改键软件可能会造成干扰（如果改掉了 `Win+空格`，覆盖层和空格循环都无法工作）。

## 卸载



```
.\build\KeySwitch.exe --remove
```

然后删除 `KeySwitch.exe`、`KeySwitch.dll`，需要的话再删除 `%LOCALAPPDATA%\KeySwitch\`。程序不会写入注册表，也不会写入 Program Files。