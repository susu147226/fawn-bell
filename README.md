# 鹿铃（Luling）

![Windows 10 / 11](https://img.shields.io/badge/Windows-10%20%2F%2011-0078D4)
![Version](https://img.shields.io/badge/version-0.6.2-2ea44f)
![Source available](https://img.shields.io/badge/license-source--available-lightgrey)

**Windows 上原生绘制的文件管理器。**

多窗口、全盘索引、空格预览、批量整理与 AI 助手都在一个 C++ 程序里完成；不依赖 Web 技术，启动、滚动和预览都保持轻快。

[下载 0.6.2](https://github.com/susu147226/fawn-bell/releases/latest) · [更新日志](docs/releases/0.6.2.md) · [English](README.en.md) · [问题反馈](https://github.com/susu147226/fawn-bell/issues)

![鹿铃主界面](docs/images/appearance.png)

## 功能一览

| 模块 | 能力 |
| --- | --- |
| 工作区 | 多标签、五种窗格布局、多窗口总览与会话恢复 |
| 搜索 | MFT 全盘索引、拼音与首字母、全文搜索、全局快速搜索 |
| 预览 | 空格预览图片、视频、文档、代码、压缩包与字体 |
| 整理 | 暂存盘、批量重命名、标签、查重、目录对比、云文件 |
| 助手 | 自然语言操作，先确认后执行，可撤销 |
| 系统集成 | 默认文件管理器、资源管理器窗口与文件对话框接管、右键菜单 |
| 外观 | 明暗主题、Mica/亚克力、动态图片与视频壁纸 |

## 工作区

- 单栏、左右分屏、上下分屏、三栏、四宫格五种布局（Ctrl+1 / 2 / 3 / 4）。每个标签页保存自己的目录、视图、排序和分组。
- 工作区把常用目录组合保存到侧栏，适合「素材 → 项目 → 交付」这类固定流程；智能视图还能记住某个文件夹的视图、排序、分组和筛选。
- Ctrl+N 新建窗口；窗口可以命名、配色。窗口总览提供并排、平铺、主次、层叠和合并，排列后能撤销；Ctrl+Tab 在窗口间切换。
- 窗格可以拖出成为新窗口，关闭的标签页和窗口可以重新打开；退出时保存窗口与标签状态。

![标签页与主题色](docs/images/tabs.png)

## 搜索

- 文件名搜索由 LulingIndex 驱动，结果随输入更新，可限定在当前文件夹或指定目录。
- 拼音全拼、首字母和多音字都能匹配：输入 `sh` 会命中「品牌设计」「城市夜景」「山湖晨雾」，命中部分高亮。
- 全文搜索覆盖代码、文本、PDF、Word、Excel 和 PowerPoint，结果边搜边显示；从结果跳转后可以返回。
- Ctrl+Shift+F 打开高级搜索；Alt+Space 呼出全局快速搜索，可把关键字、范围和筛选直接带回主窗口。
- 地址栏支持路径补全和相对路径；输入 `cmd`、`powershell`、`pwsh` 或 `wt` 会在当前目录打开终端。
- 列表上方的筛选框支持拼音，输入 `bg` 可过滤出「报告」等中文文件名。

## 预览

- 选中文件按空格：Markdown 按排版显示、代码高亮、PDF 翻页、文件夹列出内容。
- CSV / TSV / XLSX 显示为表格，JSON / XML 显示为折叠树，Jupyter Notebook 按单元格显示。
- DOCX、EPUB 和 Office 文档无需安装对应软件；压缩包显示目录树并支持包内搜索。
- 视频可以拖动、逐帧和滚轮缩放；GIF、动态 WebP 和 APNG 会播放。
- 图片在沉浸式查看器中打开，支持缩放和左右切换；图标视图可以切换成照片墙，按横竖比例铺排。
- 还支持 SVG、PSD、AI、DWG 缩略图和字体预览。

「设置 → 快速预览 · 支持的格式」列出全部格式，并检测 HEIF / HEVC / AV1 / WebP 系统扩展是否安装。

![分组视图](docs/images/group.png)

## 整理

- 复制或剪切（Ctrl+C / Ctrl+X）的文件先进入左下角暂存盘，可以跨文件夹、跨标签页收集，再一次性拖到目标位置；拖放默认复制，按住 Shift 为移动。
- 两个暂存文件可以对照位置、时间、大小和内容；文本文件支持并排 / 统一差异视图、行内高亮、仅看差异、忽略空白与大小写，F7 / Shift+F7 跳转。
- 批量重命名先预览结果再执行，支持查找替换、正则、编号和模板，完成后可撤销。
- 七种颜色标签可在鹿铃或资源管理器右键菜单里使用，侧栏按标签汇总。
- 双栏目录对比标出不同、缺失和较新的项目；重复文件查找与文件夹大小统计在后台完成。
- 云文件：在 OneDrive 等兼容的同步目录里，可以让助手保留在设备上、释放空间，或按需下载仅在线文件。

![暂存盘](docs/images/tray.png)

## 鹿铃助手

按 **Ctrl+P** 打开助手。它能读取当前文件夹和选中项，可以查找文件、整理和重命名、批量加标签、查找重复文件、查看磁盘占用或修改设置。

- 所有修改先列成方案，确认后才执行；完成的操作可以撤销。清理建议以卡片呈现，逐项勾选。
- 支持语音输入；对话随窗口保存，重启后可以继续。
- 设置页按服务保存 API Key、选择默认模型并测试连接。
- 可以接入外部 MCP 服务器作为助手的工具；Claude 等外部 AI 应用也可以通过 MCP 使用鹿铃，每一步都由鹿铃确认。

![鹿铃助手](docs/images/ai.png)

模型服务的费用、可用性与数据处理规则由对应提供方决定；语音只在点击麦克风后上传，不在本机保存。

## Windows 集成

- 可以把鹿铃设为默认文件管理器，接管文件夹打开、Win+E 和「此电脑」；按住 Shift 仍打开资源管理器，随时可以关闭并恢复。
- 接管其他程序打开的资源管理器窗口（实验）：新窗口先隐藏，选中项稳定后再接管，避免闪烁；原窗口只在页面显示后关闭，多标签窗口不会被误关。
- 打开 / 保存对话框接管（实验）：其他程序使用标准对话框时显示鹿铃选择器，关闭开关立即恢复系统对话框。
- 右键菜单合并资源管理器与 Windows 11 新式菜单项，自带项可以隐藏。
- 支持开机启动到托盘、指定默认位置；文件被占用时列出占用进程，可结束进程后重试。

## 外观

浅色、深色或跟随系统，标题栏一键切换；主题色、Mica / 亚克力窗口效果、界面透明度和背景模糊都可以调整。

背景图支持 GIF、WebP、APNG 动态图片和视频并循环播放。文字渲染有「自动 / 清晰 / 平滑」三档，列表行高可紧凑、标准或宽松；侧栏分区可拖动排序、折叠和隐藏。

![设置页](docs/images/settings.png)

## 下载与安装

| 版本 | 适用系统 | 文件 |
| --- | --- | --- |
| 标准安装版 | Windows 10 / 11 x64 | `LulingSetup-0.6.2.exe` |
| 含增强包安装版 | Windows 10 / 11 x64 | `LulingSetup-0.6.2-full.exe` |
| 免安装版 | Windows 10 / 11 x64 | `Luling-0.6.2-portable-win-x64.zip` |

安装版可以注册 **LulingIndex** 服务，用全盘索引实现即时搜索；含增强包版本自带图片、RAW、压缩包、视频和转码能力。免安装版解压即用，同样包含增强包，设置与缓存在用户应用数据目录，索引服务需要安装版。

应用启动后自动检查更新，也可以在「设置 → 关于与诊断」中手动检查。更新清单和安装包依次尝试 ghproxy.net、gh-proxy.com 和 GitHub，所有来源都必须通过签名与安装包校验。

## 构建

需要 Windows x64、Visual Studio 2022 C++ 工具（v143）、CMake 3.25+ 和 Ninja；打包另需 PowerShell 7.2+ 与 Python 3。

```powershell
# 配置并构建发布版本（也可使用 CMakePresets.json 的 x64-debug / x64-release）
.\build_release.bat

# 运行
.\build\luling.exe

# 回归测试（cmake/tests.cmake 注册；scripts/build_release_ci.ps1 是发布门禁）
pwsh ./scripts/run_tests.ps1
```

技术栈为 C++20、Win32、Direct2D 和 DirectComposition。发布脚本会校验固定版本的 LumaText SDK（`cmake/lumatext-sdk.json` 中的清单 SHA-256），未找到时回退 DirectWrite。

更多：[自动更新与发布](docs/automatic-updates.md) · [Windows 兼容性](docs/windows-compatibility.md) · [索引存储与迁移](docs/index-migration.md)

## Star 历史

[![Star History Chart](https://api.star-history.com/svg?repos=susu147226/fawn-bell&type=Date)](https://star-history.com/#susu147226/fawn-bell&Date)

## 许可与致谢

本仓库是**源码可见的专有软件**，不是开源项目。

- 本项目作者原创的代码、资源与文档：版权归 云舒眠眠，条款见 [LICENSE-luling.md](LICENSE-luling.md)（允许个人非商业获取、编译、运行与本地修改；禁止商业使用、再分发、更换许可证或移除署名）。
- 本仓库包含基于 [Pulse](https://github.com/jimmgreen/pulse) v1.0.53 的代码，该部分依 [Apache License 2.0](LICENSE) 授权。来源、修改声明与第三方组件清单见 [NOTICE](NOTICE)。
- `third_party/` 下的组件（SQLite、md4c、ib-pinyin-cpp、LZMA SDK、PDFium、LumaText SDK）各自遵循随附的许可证原文，逐项列于 NOTICE。
- 预览增强包不随仓库分发，由应用运行时按需下载；其名称与许可证文本在「设置 › 快速预览 › 支持的格式」中可见。
