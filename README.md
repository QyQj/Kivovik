<img src="assets/Kivovik.svg" align="right" width="96" height="96" alt="Kivovik 图标">

# Kivovik · 回映

**Kivovik 是一款面向 Windows 的局域网远程桌面与游戏串流工具。** 两端运行同一个程序，无需注册账号或搭建中转服务器。

[Features](#features) · [当前限制](#当前限制) · [尚未实现](#尚未实现) · [首次连接](#首次连接) · [从源码构建](#从源码构建) · [参与开发](#参与开发) · [许可证](#许可证)

## Features

- **设备发现与配对**　自动发现局域网内的设备，也可通过 IPv4 直连。支持配对码确认、撤销控制权和取消配对。
- **桌面采集与显示**　通过 DXGI 桌面复制或 Windows Graphics Capture（WGC）采集主屏幕，支持窗口和全屏显示。
- **视频编解码**　自动模式优先选择两端均支持硬件加速的 AV1，其次是 HEVC，否则使用 H.264。也可手动选择编码格式和编码方式。
- **自适应串流**　根据网络状况动态调整码率和编码分辨率。可自定义码率上限，并按设备能力选择 30、60、90、120 或 144 FPS 的帧率上限。
- **键鼠控制**　支持调节游戏鼠标速度、在控制端绘制光标和透传系统快捷键。
- **双向文件传输**　通过双栏文件管理器上传或下载文件和文件夹，支持拖放、限速、暂停和继续。每次远控首次打开时，右栏默认进入被控端桌面，点「此电脑」可切换磁盘。桌面不可访问或对端不支持此功能时，右栏显示磁盘列表。
- **断线重连**　连接中断时暂停键鼠输入，在原窗口自动尝试重连。
- **实时统计**　显示帧率、码率、往返延迟、UDP 丢包率和编解码耗时。

## 当前限制

目前双机实测仅覆盖 **AMD 硬件编码（被控端）→ NVIDIA 硬件解码（控制端）**。其他组合尚未完成双机验证，包括两端互换角色或使用 Intel 显卡。实际可用的编码格式和硬件加速能力取决于两端的显卡和驱动。

- **平台与网络**　两端均需运行 Windows x64，使用可直连的 IPv4 地址。同一时间只能与一台设备建立远控会话。
- **显示与输入**　只共享被控端主屏幕，无法切换到其他显示器。字符由被控端的键盘布局和输入法决定。使用美式英文布局时，左、右 `Shift` 配合主键区的 `/` 都可输入 `?`。`Ctrl+Alt+Del` 和 `Win+L` 不会发送到远端。
- **文件传输**　每次只能运行一个任务，可包含多个文件和文件夹。仅支持固定磁盘上的普通文件和目录，不支持网络共享、符号链接、目录联接或硬链接。

## 尚未实现

- 系统声音串流、麦克风转发和游戏手柄输入。
- 跨设备剪贴板同步。`Ctrl+C` 和 `Ctrl+V` 只转发按键，两台电脑仍各用自己的剪贴板。
- 从远端桌面直接拖文件到本机资源管理器。目前请使用「控制中心 → 文件传输」。
- 文件断点续传。暂停的任务可以继续，连接断开后需重新传输。
- HDR 串流及 HEVC、AV1 原生 4:4:4 编码。H.264 已有 AVC444v2 双子帧模式，目前仅通过本机硬件测试。
- 内置 NAT 穿透和中继服务。

## 首次连接

准备两台位于可信局域网内的 Windows x64 电脑，运行[同一版本的 Kivovik](#从源码构建)。

> [!WARNING]
> Kivovik 启动时会请求管理员权限。首次配对成功后，控制端默认可以操作键鼠，也可以读写被控端进程有权访问的固定磁盘文件，无需单独授权共享目录。只与信任的设备配对，避免将服务直接暴露在公网。

1. **被控端**打开「允许本机被控制」。如果 Windows 防火墙提示放行，请仅允许可信的专用网络。
2. **控制端**从「附近设备」选择目标电脑。如果列表为空，输入被控端的 IPv4 地址，点击「连接」。
3. **两端**核对屏幕上的 8 位配对码。完全一致时，分别点击「两边配对码一致」。
4. **控制端**将鼠标移入远程画面即可操作。按 `F12` 临时释放键鼠，按 `Ctrl+Alt+Shift+X` 切换全屏。

关闭远程画面会断开本次连接。关闭连接页通常只会收起到托盘。要阻止后续访问，请在被控端关闭「允许本机被控制」，或在「已配对设备」中撤销对应设备的控制权。

**能发现设备但连不上？** 配对和会话默认使用 TCP 47980。视频与键鼠使用协商的 UDP 端口，文件传输另用临时 TCP 端口。请检查两台电脑的防火墙是否允许 Kivovik 在专用网络通信。若网络禁用组播，可跳过自动发现，直接输入 IPv4 地址。

## 从源码构建

在 Windows x64 上安装以下工具。首次配置需要联网，CMake 会通过 Git 获取 KCP 1.7.1、AMD AMF SDK 1.5.3、nv-codec-headers n12.1.14.1 和 Intel libvpl v2.15.0。NVENC 接口和 oneVPL 2.x 硬件实现由显卡驱动提供，oneVPL 调度库静态链接到程序。

- Visual Studio 的「使用 C++ 的桌面开发」工作负载、支持 C++23 标准库模块的 MSVC 和 Windows SDK。
- Git、CMake 4.5 或更高版本、Ninja。
- Qt 6.8 或更高版本的 MSVC x64 套件，包含 Network、Quick、Quick Controls 和 FluentWinUI3 样式。推荐使用已验证的 Qt 6.12.1。
- [FFmpeg 8.1 Windows x64 GPL shared SDK](https://github.com/FFmpeg-Builds/FFmpeg-Builds/releases)。选择名称含 `win64-gpl-shared` 的 8.1 构建，解压后应有 `bin`、`include`、`lib` 和 `LICENSE.txt`。软件编解码使用 libx264、libx265、libaom-av1 和 libdav1d。

打开 **x64 Developer PowerShell**，将下面的 Qt 和 FFmpeg 示例路径换成本机的安装目录。

```powershell
git clone https://github.com/QyQj/Kivovik.git
Set-Location Kivovik

$qt = 'C:\Qt\6.12.1\msvc2022_64'
$ff = 'C:\SDK\ffmpeg-8.1-win64-gpl-shared'
$env:PATH = "$qt\bin;$ff\bin;$env:PATH"

cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$qt" "-DFFMPEG_ROOT=$ff"
cmake --build build
.\build\Kivovik.exe
```

以上命令在当前终端使用 Qt 运行库。换一台电脑运行时，也要准备相应的 Qt DLL、QML 模块、插件和 FFmpeg DLL。单独复制 `Kivovik.exe` 无法运行。

## 参与开发

- [应用和界面](src/app/)负责 Windows 输入、远程窗口和画面呈现，界面组件在 [qml/](qml/)。
- [会话](src/session/)负责配对、授权与重连。[文件传输](src/file_transfer/)处理目录浏览和传输任务。
- [视频引擎](src/video/)负责采集、编解码、EjyStream 传输和 EjyCC 拥塞控制。

构建完成后，在同一个终端运行软件编解码、回环网络和 QML 测试。QML 测试需要 Qt Quick Test 和 `qmltestrunner`，请在 Windows 桌面会话中使用与程序相同的 FluentWinUI3 样式。

```powershell
.\build\kivovik_phase_one_tests.exe --software-only
& "$qt\bin\qmltestrunner.exe" -input .\tests\qml -style FluentWinUI3 -o "build/qml-tests.txt,txt"
Get-Content .\build\qml-tests.txt -Tail 2
```

[提交问题](https://github.com/QyQj/Kivovik/issues)时，请附上复现步骤、两端 Windows 版本、显卡型号以及实际编解码方式。可从「控制中心 → 工具 → 打开诊断日志」提取相关时段。请先移除设备名、地址和个人路径，不要上传配对码或身份配置文件。

## 许可证

Kivovik 仅按 [GNU GPL 第 3 版](LICENSE)（`GPL-3.0-only`）授权。第三方组件各自保留原许可。分发可执行程序前，请阅读[依赖许可与分发说明](docs/third-party.md)。
