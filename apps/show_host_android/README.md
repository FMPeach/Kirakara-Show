# Android Show Host

Android 端使用 arm64-v8a、API 29+、NDK 28.2.13676358 和 CMake 3.22.1。系统提供图形与媒体设备，Show 独立链接 Skia。开发机上准备好对应的 Android SDK 后，在 Show 根目录执行：

```powershell
.\apps\show_host_android\prepare_skia.ps1
```

脚本在本地的 `build-deps/android` 准备 [m159.1 头文件](https://github.com/rust-skia/skia/tree/be6e1e7c0e0aa59be3cc8fd280ea479ce2c3f000) 和 [rust-skia 的 Android Ganesh / GL / textlayout 静态包](https://github.com/rust-skia/skia-binaries/releases/tag/0.159.0)，校验版本与压缩包 SHA-256。只链接 C++ 静态库。自备相同依赖时，可设置 `KIRAKARA_SKIA_INCLUDE_DIR` 和 `KIRAKARA_SKIA_ANDROID_LIB_DIR` 指向源码根目录和库目录。保留包中的 LICENSE_SKIA 和使用的第三方组件声明。

应用端通过 `KIRAKARA_SHOW_ROOT` 指向这份 Show 源码。两个工程可以单独检出，Windows 和 macOS 构建不需要这些依赖。
