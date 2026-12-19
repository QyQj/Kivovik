<img src="assets/Kivovik.svg" align="right" width="96" height="96" alt="Kivovik 图标">

# Kivovik · 回映

**Kivovik 是一款面向 Windows 的局域网远程桌面与游戏串流工具。** 两端运行同一个程序，无需注册账号或搭建中转服务器。

[Features](#features) · [视频编码与色度](#视频编码与色度) · [当前限制](#当前限制) · [尚未实现](#尚未实现) · [首次连接](#首次连接) · [从源码构建](#从源码构建) · [参与开发](#参与开发) · [许可证](#许可证)

## Features

- **设备发现与配对**　自动发现局域网内的设备，也可通过 IPv4 直连。支持配对码确认、撤销控制权和取消配对。
- **桌面采集与显示**　通过 DXGI 桌面复制或 Windows Graphics Capture（WGC）采集主屏幕，支持窗口和全屏显示。
- **视频编解码**　支持 H.264、HEVC 和 AV1，可选择 4:2:0 或 4:4:4。被控端按采集显卡直接调用 AMD AMF、NVIDIA NVENC 或 Intel oneVPL（Quick Sync Video）。
- **自适应串流**　根据网络状况和画面变化调整码率与编码分辨率，按需请求关键帧。缩放只改变编码尺寸，原桌面和鼠标坐标保持不变。可自定义码率上限，并按设备能力选择 30、60、90、120 或 144 FPS 的帧率上限。
- **键鼠控制**　支持调节游戏鼠标速度、在控制端绘制光标和透传系统快捷键。
- **双向剪贴板**　远控建立后，任一端新复制的纯文本和图片都会自动同步，可在另一端直接粘贴。连接和重连时保留各自原有内容。
- **双向文件传输**　通过双栏文件管理器上传或下载文件和文件夹，支持拖放、限速、暂停和继续。每次远控首次打开时，右栏默认进入被控端桌面，点「此电脑」可切换磁盘。桌面不可访问或对端不支持此功能时，右栏显示磁盘列表。
- **断线重连**　连接中断时暂停键鼠输入，在原窗口自动尝试重连。
- **实时统计**　显示帧率、码率、往返延迟、UDP 丢包率和编解码耗时。

## 视频编码与色度

在「编码 → 编码格式」选择 H.264、HEVC 或 AV1，再到「画质 → 色度采样」选择 4:2:0 或 4:4:4。自动模式按双方共同支持的硬件能力优先选择 AV1，其次是 HEVC，最后是 H.264。串流统计会显示实际使用的路径。

| 编码格式 | 4:2:0 | 4:4:4 |
| --- | --- | --- |
| H.264 | 单帧 | AVC444v2 双子帧 |
| HEVC | 单帧 | 被控端通过原生硬编检测、控制端通过原生硬解检测时使用原生单帧，否则在双方支持时使用双子帧 |
| AV1 | 单帧 | 双子帧 |

**4:2:0** 适合带宽有限的连接。「硬件优先」下，硬编不可用时会回退到同格式软件编码。再次选择「硬件优先」可重试。

**4:4:4** 适合阅读彩色文字和查看细线。两端都需要相应的硬件支持。AMD、NVIDIA 和 Intel 共用采集与编码双线程流水线。GPU 先完成光标合成、缩放和画面变化检测，保留完整的 RGB 色度信息。

- **原生 HEVC**　被控端使用 NVENC 或 Intel QSV，控制端通过 FFmpeg 调用 NVDEC 或 Intel QSV。桌面像素始终在 GPU 上处理，不经过 NV12。
- **双子帧**　GPU 将画面拆成主图和辅图，各用一张 NV12 纹理。两张图共用一个编码器和同一份码率预算，按一帧桌面传输。控制端依次硬解，再在 GPU 上合成一张完整画面。

## 当前限制

双机实测覆盖 **AMD 硬件编码（被控端）→ NVIDIA 硬件解码（控制端）**。在 AMD Radeon 780M 上，H.264、HEVC 和 AV1 双子帧 4:4:4 已通过本机回环测试，包括关键帧恢复和编码格式切换。NVIDIA、Intel 原生硬编和 HEVC 原生 4:4:4 仍待对应硬件实测。实际可用的编码格式和硬件加速能力取决于两端的显卡和驱动。

- **平台与网络**　两端均需运行 Windows x64，使用可直连的 IPv4 地址。同一时间只能与一台设备建立远控会话。
- **显示与输入**　只共享被控端主屏幕，无法切换到其他显示器。字符由被控端的键盘布局和输入法决定。使用美式英文布局时，左、右 `Shift` 配合主键区的 `/` 都可输入 `?`。`Ctrl+Alt+Del` 和 `Win+L` 不会发送到远端。
- **剪贴板**　两端都支持时自动启用。纯文本按 UTF-8 计算，最多 1 MiB。图片最多 16,777,216 像素，单边不超过 16,384 像素，PNG 编码后不超过 32 MiB。超限内容和清空操作不传输。剪贴板同时提供图片和文字时优先同步图片。富文本不保留排版，文件和文件夹请用「控制中心 → 文件传输」。
- **文件传输**　每次只能运行一个任务，可包含多个文件和文件夹。仅支持固定磁盘上的普通文件和目录，不支持网络共享、符号链接、目录联接或硬链接。

## 尚未实现

- 系统声音串流、麦克风转发和游戏手柄输入。
- 从远端桌面直接拖文件到本机资源管理器。目前请使用「控制中心 → 文件传输」。
- 文件断点续传。暂停的任务可以继续，连接断开后需重新传输。
- HDR 串流和 AV1 原生单帧 4:4:4。
- 内置 NAT 穿透和中继服务。

## 首次连接

准备两台位于可信局域网内的 Windows x64 电脑，运行[同一版本的 Kivovik](#从源码构建)。

> [!WARNING]
> Kivovik 启动时会请求管理员权限。首次配对成功后，控制端默认可以操作键鼠，也可以读写被控端进程有权访问的固定磁盘文件，无需单独授权共享目录。远控期间两端新复制的文字和图片会自动发送给对方，包括密码和验证码。按 `F12` 释放键鼠或最小化窗口后仍会同步。复制敏感内容前请先断开远控。只与信任的设备配对，避免将服务直接暴露在公网。

1. **被控端**打开「允许本机被控制」。如果 Windows 防火墙提示放行，请仅允许可信的专用网络。
2. **控制端**从「附近设备」选择目标电脑。如果列表为空，输入被控端的 IPv4 地址，点击「连接」。
3. **两端**核对屏幕上的 8 位配对码。完全一致时，分别点击「两边配对码一致」。
4. **控制端**将鼠标移入远程画面即可操作。按 `F12` 临时释放键鼠，按 `Ctrl+Alt+Shift+X` 切换全屏。

每台电脑只运行一个 Kivovik 主程序。关闭连接页通常只会收起到托盘，在同一桌面再次启动会唤回原窗口。要完全退出，请在托盘菜单选择「退出 Kivovik」。

关闭远程画面会断开本次连接。要阻止后续访问，请在被控端关闭「允许本机被控制」，或在「已配对设备」中撤销对应设备的控制权。

**能发现设备但连不上？** 配对、会话控制和剪贴板同步共用 TLS 连接，默认使用 TCP 47980。视频与键鼠使用协商的 UDP 端口，文件传输另用临时 TCP 端口。请检查两台电脑的防火墙是否允许 Kivovik 在专用网络通信。若网络禁用组播，可跳过自动发现，直接输入 IPv4 地址。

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

软件回归用 HEVC RExt 红蓝细线检查全色度码流，覆盖两端能力协商和原生首帧显示失败后的双子帧重试。运行 `.\build\kivovik_phase_one_tests.exe --startup-desktop --444` 可检查 H.264 真实桌面经本机 UDP 回环传输、硬解和刷新。追加 `--hevc` 或 `--av1` 可检查对应格式。

可在支持硬件编解码的 Windows 桌面运行 `.\build\kivovik_phase_one_tests.exe --hardware-desktop --444 --dxgi`，检查 H.264 的 4:4:4 色彩重建、双子帧回环传输、关键帧恢复和 WGC/DXGI 切换。追加 `--hevc` 或 `--av1` 可测对应格式。HEVC 还检查 GPU 上的全色度转换和码流格式。只有两端均通过能力检测才会实测原生硬件路径。测试还检查原生硬编在运行中从 6 Mbps 切换到 4 Mbps、静屏刷新，以及从 640×360 降到 480×270 再恢复时的解码结果。双子帧测试通过持续运动和静屏触发自动缩放。

[提交问题](https://github.com/QyQj/Kivovik/issues)时，请附上复现步骤、两端 Windows 版本、显卡型号以及实际编解码方式。可从「控制中心 → 工具 → 打开诊断日志」提取相关时段。请先移除设备名、地址和个人路径，不要上传配对码或身份配置文件。

## 许可证

Kivovik 仅按 [GNU GPL 第 3 版](LICENSE)（`GPL-3.0-only`）授权。第三方组件各自保留原许可。分发可执行程序前，请阅读[依赖许可与分发说明](docs/third-party.md)。
