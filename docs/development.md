# 开发指南

## 准备环境

Windows 开发需要：

- Windows 10 或 Windows 11 x64
- CMake 3.20 或更新版本
- Ninja，或安装了“使用 C++ 的桌面开发”的 Visual Studio
- Windows SDK

部分媒体 smoke 会调用 FFmpeg；只有运行这些测试时才需要把 `ffmpeg` 加入 `PATH`。

## 构建

最简单的方式是：

```powershell
.\build-release.bat
```

也可以手动构建：

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

各平台的宿主库在对应平台构建后汇集到 Show 仓库的 `build/bin/`：

| 平台 | 文件 |
|---|---|
| Windows x64 | `libshow_host.dll` |
| [Android arm64-v8a](../apps/show_host_android/README.md) | `libshow_host.so` |
| macOS arm64 | `libshow_host.dylib` |

Android 和 macOS 构建 `kirakara_host` 时，Release、RelWithDebInfo 和 MinSizeRel 会额外输出一份
供打包的库。Android 默认只构建正常播放的宿主。

Windows 下还可用 `kirakara_show_demo.exe` 调试歌词和参数，用 `kirakara_video_demo.exe` 预览视频、标题和字幕。

## 运行测试

```powershell
ctest --test-dir build --output-on-failure
```

只想构建库和演示程序时，可以在首次配置时加入：

```powershell
-DKIRAKARA_BUILD_TESTS=OFF
```

## 生成 Smoke 媒体

仓库不附带测试视频。安装 FFmpeg 后可以生成两组短视频和音频：

```powershell
.\tools\make_smoke_fixtures.ps1
```

文件默认写到：

```text
%TEMP%\kira_fixtures
```

脚本完成后会显示 Native Stage 和 Cast smoke 的完整运行命令。

## 排查 Native Stage

需要观察实体第二屏或 Flutter 预览的运行情况时：

```powershell
$env:KIRAKARA_NATIVE_STAGE_DIAGNOSTICS = '1'
```

从同一个终端启动应用或 smoke。Show 会定期把摘要输出到终端和 Windows 调试输出，不会自动
创建日志文件。测试结束后关闭终端，或删除该环境变量即可：

```powershell
Remove-Item Env:KIRAKARA_NATIVE_STAGE_DIAGNOSTICS
```

分析卡顿时建议同时记录：

- Show 输出的帧率与缓冲状态；
- 任务管理器中的 3D、Video Decode 和 Video Processing；
- GPU 频率、温度与是否处于电池模式；
- 是否同时打开 Flutter 预览或实体第二屏。

## 检查实体 Stage 图层

需要对照窗口最终画面时，可以单独构建并运行：

```powershell
cmake --build build --target kirakara_show_native_scene_window_tests
.\build\kirakara_show_native_scene_window_tests.exe
```

测试会短暂显示一个小窗口，检查五层遮挡、透明度、缩放和失败后的画面恢复。像素读回只存在于测试入口。
可用 `KIRAKARA_LAYER_TEST_GPU=Intel` 或 `NVIDIA` 选择本机适配器；指定设备不存在时测试会失败。

`kirakara_show_overlay_layer_benchmark` 提供旧局部合成与新图层输出的交错对照。
通过 `KIRAKARA_LAYER_TEST_KRL` 指定素材，`KIRAKARA_LAYER_TEST_TIME` 指定覆盖浮窗的时刻；
`KIRAKARA_LAYER_BENCH_OUTPUT` 可选 `physical`、`both`、`preview`。
CPU 提交耗时、GPU 时间戳区间和整卡功耗应分别看待；运行对照时保持输出条件一致，并避免并行媒体测试。

## 排查 Cast

一般问题先使用 `show_host_get_cast_pipeline_stats()` 查看累计统计。需要定位短暂卡顿时，可以在
启动 Cast 前临时开启详细轨迹：

```c
show_host_set_cast_pipeline_trace_enabled(host, true);
show_host_start_cast_stream(host, 0);
```

轨迹保存在内存中，不会自动写入磁盘。完成排查后关闭即可，正式运行不建议长期启用。

## 修改公共接口

修改 `show_host_api.h` 后，需要运行完整测试并确认导出列表没有意外变化。需要更新导出基线时：

```powershell
.\tools\show_host_abi.ps1 `
  -Dll .\build\bin\libshow_host.dll `
  -Baseline .\tests\abi\show_host_exports.txt `
  -Update
```

只有明确新增或删除接口时才更新基线。

## 修改 Cast Shader

修改 `apps/show_host/cast/shaders/nv12_overlay.hlsl` 后，按照同目录 README 中的命令重新生成
Shader 字节码，并运行相关测试。

## 提交前检查

```powershell
cmake --build build
ctest --test-dir build --output-on-failure
git diff --check
```

涉及画面效果时，还应分别查看歌词 Demo、视频 Demo，以及实际的 Stage 或 Cast 输出。自动测试
通过不代表肉眼效果一定正确。
