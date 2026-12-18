# Third-Party Notices

Kirakara Show 自有代码使用仓库根目录中的 [MIT License](LICENSE)。以下第三方组件保留各自
版权和许可证，完整条款见各组件的许可证链接。

## Skia（Android / macOS）

两个平台使用 [Skia m159.1](https://github.com/rust-skia/skia/blob/be6e1e7c0e0aa59be3cc8fd280ea479ce2c3f000/LICENSE)（BSD-3-Clause，Copyright © 2011 Google Inc.），
静态库来自 [rust-skia/skia-binaries 0.159.0](https://github.com/rust-skia/skia-binaries/releases/tag/0.159.0)。
Android 使用 Ganesh GL、SkShaper 和 SkUnicode，macOS 使用 Ganesh Metal 和系统 CoreText。

| 用途 | 组件与许可证 |
|---|---|
| 色彩与图像 | [skcms](https://github.com/rust-skia/skia/blob/be6e1e7c0e0aa59be3cc8fd280ea479ce2c3f000/modules/skcms/LICENSE)（BSD-3-Clause）、[libpng](https://github.com/pnggroup/libpng/blob/libpng16/LICENSE)（libpng）、[libjpeg-turbo](https://github.com/libjpeg-turbo/libjpeg-turbo/blob/main/LICENSE.md)（IJG / BSD / zlib）、[Wuffs](https://github.com/google/wuffs-mirror-release-c/blob/3bbda65fd6e7266f6cd80bc48f0c7ebce4e8f24b/LICENSE)（MIT / Apache-2.0） |
| 压缩与解析 | [zlib](https://github.com/madler/zlib/blob/develop/LICENSE)（zlib）、[Expat](https://github.com/libexpat/libexpat/blob/master/expat/COPYING)（MIT） |
| Android 字体与文字 | [FreeType](https://freetype.org/license.html)（FTL）、[HarfBuzz](https://github.com/harfbuzz/harfbuzz/blob/316e8022228475d7cf35c2b08f6acd5ebf93da57/COPYING)（Old MIT）、[ICU](https://github.com/unicode-org/icu/blob/main/LICENSE)（Unicode） |
| Android C++ 运行库 | [LLVM libc++](https://github.com/llvm/llvm-project/blob/main/libcxx/LICENSE.TXT)（Apache-2.0 with LLVM Exceptions） |

具体依赖版本见 [Skia DEPS](https://github.com/rust-skia/skia/blob/be6e1e7c0e0aa59be3cc8fd280ea479ce2c3f000/DEPS)。Kirakara-App 在「设置 → 版本 → 第三方许可证」中提供离线声明。

## Signalsmith Stretch

- Project: Signalsmith Stretch
- Upstream: <https://github.com/Signalsmith-Audio/signalsmith-stretch>
- Copyright: Copyright (c) 2022 Geraint Luff / Signalsmith Audio Ltd.
- License: MIT
- Local license: [third_party/signalsmith-stretch/LICENSE.txt](third_party/signalsmith-stretch/LICENSE.txt)

## Signalsmith Linear

- Project: Signalsmith Linear
- Upstream: <https://github.com/Signalsmith-Audio/linear>
- Copyright: Copyright (c) 2025 Signalsmith Audio
- License: MIT
- Local license: [third_party/signalsmith-linear/LICENSE.txt](third_party/signalsmith-linear/LICENSE.txt)

## Lucide icons

- Project: Lucide
- Upstream: <https://github.com/lucide-icons/lucide>
- Copyright: Copyright (c) 2026 Lucide Icons and Contributors
- License: ISC；Feather 衍生的 `smartphone` 图标另保留 MIT 声明
- Local license: [third_party/lucide/LICENSE.txt](third_party/lucide/LICENSE.txt)

观众浮窗使用其中的 `wifi`、`smartphone` 和 `ethernet-port` 图标。播放操作提示使用
`play`、`pause`、`rotate-ccw`、`skip-forward`、`audio-lines`、`mic`、`volume-1` 和 `volume-2`。
