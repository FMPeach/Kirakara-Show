# 工作原理

Kirakara Show 接收视频、歌词和音频文件，根据当前播放时间生成完整的 KTV 画面。它可以把
画面显示在本机第二块屏幕，也可以编码成局域网投屏使用的视频流。

## 从文件到画面

```text
视频 + KRL/LRC + 原唱/伴奏
              │
              v
        解析歌词和配置
              │
              v
      按播放时间计算字幕状态
              │
              v
       合成视频、标题和歌词
              │
       ┌──────┴──────┐
       v             v
   本机 Stage      Cast 视频流
```

字幕不是按输出帧数向前推进的。即使电脑短暂忙碌，下一帧也会直接显示当前播放时间对应的
歌词状态，不会从旧画面开始追赶。

## 主要组成

### 歌词核心

负责读取 KRL/LRC、处理逐字时间戳、注音、角色、段落、淡入淡出和指示灯。主要代码位于：

```text
include/kirakara/show/
src/
```

### Windows 渲染器

使用 DirectWrite、Direct2D 和 D3D11 绘制文字、描边、标题与背景。主要代码位于：

```text
include/kirakara/show/win32/
src/win32/
```

### ShowHost

Show 在本地或 Actions 上生成各平台的宿主库和组件清单。App 构建时只取目标平台的产物。
具体命令见[构建宿主组件](development.md#构建宿主组件)。

#### Windows x64

```mermaid
flowchart LR
  S["Show · CMake"] --> D["libshow_host.dll"]
  D --> A["App 校验 DLL 并打包"]
  A --> H["ShowHost · D3D11 / Direct2D"]
  H --> P["Flutter 预览 / 实体第二屏"]
  H --> C["Cast 投屏"]
```

#### Android arm64-v8a

```mermaid
flowchart LR
  S["Show · NDK / CMake"] --> D["libshow_host.so"]
  D --> A["Gradle 校验并打入 APK"]
  A --> L["JNI 加载，Dart 核对 ABI 和实例"]
  L --> H["MediaCodec 解码 · Skia / GLES 合成"]
  H --> P["本机预览 Surface"]
  H --> C["AVC 编码 Surface → Cast"]
```

本机预览由 AChoreographer 调度，输出 1280×720，最高 60 帧。投屏时复用同一条解码和合成路径，
依次尝试 1080p60、720p60、1080p30、720p30。停止投屏后重新绑定当前预览 Surface。

#### macOS arm64

```mermaid
flowchart LR
  S["Show · CMake"] --> D["libshow_host.dylib"]
  D --> A["Xcode 校验、嵌入 Frameworks 并签名"]
  A --> H["ShowHost · Skia / Metal"]
  H --> P["CVPixelBuffer 预览 / 实体第二屏"]
  H --> C["VideoToolbox 编码 → Cast"]
```

## 两种输出方式

| 方式 | 用途 |
|---|---|
| Native Stage | 在本机窗口或实体第二屏显示视频与字幕 |
| Cast | 生成 H.264/AAC MPEG-TS 视频流，交给上层应用投放到电视或盒子 |

两种方式使用相同的歌词文件和显示配置。开发新效果时，应同时检查本机 Stage 和 Cast 的最终
画面是否一致。

二维码、待播列表、滚动报幕和操作提醒由宿主绘制。Android 和 macOS 共用 `apps/show_host_shared/overlay/`
下的 Skia 实现，Windows 使用 `apps/show_host/overlay/` 下的 Direct2D 实现。

主控继续接收干净节目帧，实体第二屏在现有窗口内组合背景、节目和缓存卡片；Cast 将卡片与字幕
合成后编码。图片、文字和进度条分开更新，静态二维码沿用缓存。二维码图片由应用提供，手机点歌
入口变化时重新生成。

观众画面的层级从下到上依次为：背景视频、报幕、二维码或待播列表、标题与歌词、操作提醒。
多行歌词可以自然盖住卡片，播放、暂停等提醒始终显示在最上方。实体 Stage 使用同一 D3D11 设备上的
DirectComposition 表面，各层更新完成后整组提交。重复的视频帧和静止图层沿用已有内容，浮窗独立更新。
Cast 按同一层级完成编码前的绘制。
Cast 暂停或加载保帧时，浮窗沿用同一层级更新。

双屏时，标题、歌词和注音绘制成一份透明节目纹理，与背景一起提供给第二屏和干净预览。原生预览
在现有共享纹理可写时完成合成，消费较慢时等待下次交付，第二屏继续呈现。仅使用主控预览时，
沿用直接绘制整帧的路径。

报幕接收应用提供的一行纯文本，复用文字布局，在局部条带内按单调时间滚动。它的显示与
二维码、列表布局联动，滚动时间独立于媒体时钟。

## 播放时间

大多数歌曲使用音频作为播放时间基准。外链 DASH 音视频的长度可能不同，这时宿主可以选择
视频作为时间基准。具体选择方式见 [宿主集成指南](integration.md)。

标题使用歌曲正常播放时间，从 `0` 秒开始显示，不会在歌曲前额外增加一段时间。启用了标题但
没有填写文字也是合法配置，此时不会绘制标题。

## 继续阅读

- 想把 Show 接入应用：阅读 [宿主集成指南](integration.md)
- 想制作歌词：阅读 [KRL / LRC 格式](formats.md)
- 想调整画面：阅读 [JSON 配置参考](config-reference.md)
- 想编译或排查问题：阅读 [开发指南](development.md)
