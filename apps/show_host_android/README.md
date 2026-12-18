# Android Show Host

Android 端使用 arm64-v8a、API 29+、NDK 28.2.13676358 和 CMake 3.22.1。系统提供图形与媒体设备，Show 独立链接 Skia。开发机上准备好对应的 Android SDK 后，在 Show 根目录执行：

```powershell
.\tools\prepare_android_skia.ps1
```

脚本在本地的 `build-deps/android` 准备 [m159.1 头文件](https://github.com/rust-skia/skia/tree/be6e1e7c0e0aa59be3cc8fd280ea479ce2c3f000) 和 [rust-skia 的 Android Ganesh / GL / textlayout 静态包](https://github.com/rust-skia/skia-binaries/releases/tag/0.159.0)，校验版本与压缩包 SHA-256。只链接 C++ 静态库。自备相同依赖时，可设置 `KIRAKARA_SKIA_INCLUDE_DIR` 和 `KIRAKARA_SKIA_ANDROID_LIB_DIR` 指向源码根目录和库目录。保留包中的 LICENSE_SKIA 和使用的第三方组件声明。

应用端通过 `KIRAKARA_SHOW_ROOT` 指向这份 Show 源码。两个工程可以单独检出，Windows 和 macOS 构建不需要这些依赖。

## 播放和投屏

Android App 在创建 Flutter 引擎时加载 `libshow_host.so`，再由 Dart 校验 ABI 1 和库实例。视频由 MediaCodec 解到外部纹理，Skia 在同一个 EGL 上下文合成字幕。普通预览输出 1280×720，跟随 AChoreographer 节拍，最高约 60 帧。

投屏复用同一套解码和合成，输出到 AVC 硬件编码器的输入 Surface。启动时按 1080p60、720p60、1080p30、720p30 的顺序尝试，选择设备支持且能成功启动的规格。二维码、报幕和待播列表在歌词下层，操作提示在上层。切回本机时重新绑定当前有效的预览 Surface。

投屏客户端读取 `/cast/stage.ts`。暂停和重唱时，传输时间仍然向前走。视频的 EGL 时间戳和 90 kHz PTS 按选定的帧率换算，60 帧时每帧 1500 个时钟刻度，30 帧时每帧 3000 个。双声道 AAC 按每帧 1024 个样本计时。

编码器的目标关键帧间隔为 0.5 秒。每个客户端从最近的关键帧接入，随后随编码进度收取音视频数据，共用约 3 MiB 的直播缓存。

无缝换歌时，电视画面保留在上一首的末帧，等下一首的首帧就绪后再切换。停止播放或播完队列里的最后一首时，电视恢复空闲背景。
