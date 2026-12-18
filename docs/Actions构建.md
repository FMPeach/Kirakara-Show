# 在 GitHub 构建 Show 宿主

打开 **Actions → 构建Show DLL → Run workflow**，选择分支后运行。默认使用 `main`。
也可以在 `main` 或 `Actions-Test` 修改 `config/actions-build.json` 的 `request` 并推送来触发构建。

一次运行会分别构建 Windows x64、Android arm64-v8a 和 macOS arm64。
按[平台与附件名称](../README.md#获取-app-使用的宿主库)下载所需的一份，解压后保留库和
`component-manifest.json`。清单记录了目标平台、源码提交、构建编号、文件大小与 SHA-256。

附件保留 7 天。过期后可以重新运行工作流，或在本机[构建宿主组件](development.md#构建宿主组件)。
