# 依赖许可与分发说明

本仓库的 Kivovik 源码采用 [GPL-3.0-only](../LICENSE)。[构建配置](../CMakeLists.txt)从本机 SDK 或上游仓库取得依赖。下列说明适用于当前 Windows x64 构建，第三方项目的原始许可和版权声明继续有效。

| 组件 | 用途 | 当前构建的许可要点 |
| --- | --- | --- |
| [Inno Setup 简体中文译文](https://github.com/jrsoftware/issrc/blob/main/Files/Languages/ChineseSimplified.isl) | Windows 安装与卸载向导 | 译者为 Zhenghan Yang（Kira）。[源文件](../packaging/windows/ChineseSimplified.isl)保留译者署名及 Inno Setup 许可。 |
| [Virtual Display Driver 26.12.3](https://github.com/VirtualDrivers/Virtual-Display-Driver/tree/26.12.3) | Kivovik 可选虚拟屏的 IddCx 适配器、EDID 与交换链实现来源 | [MIT](https://github.com/VirtualDrivers/Virtual-Display-Driver/blob/26.12.3/LICENSE)。保留 Virtual Display 及 Microsoft Corporation 的署名。随安装包提供 `licenses/MttVDD.txt`。 |
| [Qt 6](https://doc.qt.io/qt-6/licensing.html) | Network、QML、Quick、Quick Controls、FluentWinUI3、Dialogs、Layouts 和 SVG 等 | 已核对的 Qt 6.12.1 模块提供 GPL-3.0-only 选项。分发时按实际套件的 SPDX 清单核对库、插件和内含的第三方素材，保留相应声明。 |
| [FFmpeg 8.1](https://ffmpeg.org/doxygen/trunk/md_LICENSE.html) | 直接链接 libavcodec、libavutil、libswscale 和 libswresample。音频重采样与时钟频差补偿均使用 libswresample | 本项目使用的 GPL shared 构建启用了 `--enable-gpl` 和 `--enable-version3`，包括 libx264、libx265。该构建允许选择 GPL 第 3 版。动态链接不会消除 GPL 义务。 |
| [Opus 1.6.1](https://github.com/xiph/opus/blob/v1.6.1/COPYING) | 系统声音低延迟编解码和丢包隐藏，静态链接 libopus | 随包保留上游 `COPYING` 的版权、许可和免责声明，构建时复制到 `licenses/Opus.txt`。 |
| [KCP 1.7.1](https://github.com/skywind3000/kcp/blob/1.7.1/LICENSE) | 键盘与鼠标的可靠传输 | MIT。随分发物保留版权与许可声明。 |
| [AMD AMF SDK 1.5.3](https://github.com/GPUOpen-LibrariesAndSDKs/AMF/blob/v1.5.3/LICENSE.txt) | AMD 硬件编码接口 | SDK 头文件使用 MIT 条款，保留相应版权与许可声明。运行时由显卡驱动提供，驱动有独立的分发条款。 |
| [NVENC API 12.1](https://github.com/FFmpeg/nv-codec-headers/blob/n12.1.14.1/include/ffnvcodec/nvEncodeAPI.h) | NVIDIA 编码接口声明 | 使用头文件中的 NVIDIA 许可声明。程序从系统目录加载显卡驱动提供的 nvEncodeAPI64.dll。 |
| [Intel libvpl 2.15.0](https://github.com/intel/libvpl/blob/v2.15.0/LICENSE) | Intel oneVPL 调度库和 API | MIT。静态链接调度库，运行时选择与采集设备匹配的 Intel 硬件实现。 |

[KivovikDisplay](../drivers/windows/virtual_display) 使用独立设备标识、INF、DLL 和目录签名。源码包括对上游 [Driver.cpp](https://github.com/VirtualDrivers/Virtual-Display-Driver/blob/26.12.3/Virtual%20Display%20Driver%20%28HDR%29/MttVDD/Driver.cpp) 的修改，保留了[上游许可](../drivers/windows/virtual_display/LICENSE.txt)。默认从源码构建，驱动包仅在选中虚拟屏时安装。未随附上游安装器、控制程序、配置文件或已签名二进制包。

## FFmpeg 的两个配置选项

`--enable-gpl` 允许编入依赖 GPL 的组件，例如 libx264 和 libx265。启用后，整个 FFmpeg 构建适用 GPL。`--enable-version3` 允许使用需要第 3 版许可的组件，与前一选项同时启用时适用 GPL 第 3 版或后续版本。Kivovik 对组合程序选择第 3 版。两个选项都用于编译 FFmpeg，无需传给 Kivovik 的 CMake 命令。

## 发布 Windows 程序前

1. **确认实际依赖。** 用所选 SDK 的 `ffmpeg -version` 查看配置，用 `ffmpeg -L` 查看许可。不要分发启用了 `--enable-nonfree` 的 FFmpeg 构建。更换 SDK 后重新检查所含编解码器和外部库。
2. **保留许可与署名。** 随包提供 Kivovik 的 GPL 正文、第三方版权和许可文本。构建目录的 `licenses/` 包含 KCP、Opus、AMF、NVENC、Intel VPL 和 FFmpeg 的许可文件。另行核对 [Qt 的第三方组件](https://doc.qt.io/qt-6/licenses-used-in-qt.html)、FFmpeg 所含外部库以及运行库的声明。应用使用 Windows 系统字体，勿随包复制字体文件。
3. **提供对应源码。** 如果通过网络提供二进制下载，可在同一下载页为接收者提供等效、无需额外付费的对应源码下载。覆盖实际发布版本、所用的 GPL 依赖及其所需源码、补丁、构建和安装脚本。保留编译配置，确保可取得的源码与分发版本一致。详见 [GPL 第 3 版第 1、6 条](../LICENSE)。
4. **区分软件许可和专利许可。** AMF 的标准声明未授予视频编码标准相关的专利许可。根据发布地区和用途，另行评估 H.264、HEVC 等技术的专利要求。参见 [FFmpeg 的法律说明](https://ffmpeg.org/legal.html)和 [AMF 的标准声明](https://github.com/GPUOpen-LibrariesAndSDKs/AMF/blob/v1.5.3/LICENSE.txt)。
