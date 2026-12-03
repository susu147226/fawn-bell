# Luling (鹿铃)

![Windows 10 / 11](https://img.shields.io/badge/Windows-10%20%2F%2011-0078D4)
![Version](https://img.shields.io/badge/version-0.6.3-2ea44f)
![Source available](https://img.shields.io/badge/license-source--available-lightgrey)

**A natively rendered file manager for Windows.**

Multiple windows, whole-disk indexing, Space-bar previews, batch organization and an AI assistant — all in one C++ program, with no web runtime between you and your files.

[Download 0.6.3](https://github.com/susu147226/fawn-bell/releases/latest) · [Release notes](docs/releases/0.6.3.md) · [简体中文](README.md) · [Report an issue](https://github.com/susu147226/fawn-bell/issues)

![The Luling main window](docs/images/appearance.png)

## At a glance

| Area | What it does |
| --- | --- |
| Workspace | Tabs, five pane layouts, a multi-window overview and session restore |
| Search | MFT whole-disk index, pinyin and initials, content search, global quick search |
| Preview | Pictures, video, documents, code, archives and fonts from Space |
| Organize | Staging tray, batch rename, tags, duplicates, folder compare, cloud files |
| Assistant | Natural-language actions, confirmed before they run, undoable afterwards |
| Integration | Default file manager, Explorer-window and file-dialog takeover, context menu |
| Appearance | Light and dark themes, Mica/acrylic, animated and video wallpapers |

## Workspace

- Five layouts — single, split left/right, split top/bottom, three panes and quad (Ctrl+1/2/3/4). Each tab keeps its own folder, view, sort and grouping.
- Workspaces store frequently used folder sets in the sidebar for workflows such as "source → project → delivery"; smart views remember a folder's view, sort, grouping and filter.
- Ctrl+N opens a window; windows can be named and colour-marked. The window overview arranges them side by side, tiled, primary/secondary, stacked or merged, and can undo the arrangement; Ctrl+Tab switches between windows.
- A pane can be dragged out into its own window, and closed tabs and windows can be reopened. Windows and tabs are saved on exit.

![Tabs and colour marks](docs/images/tabs.png)

## Search

- File-name search runs on LulingIndex and updates as you type, scoped to the current folder or any chosen directory.
- Full pinyin, initials and polyphonic characters match: `sh` finds 品牌设计, 城市夜景 and 山湖晨雾, with the matched part highlighted.
- Content search covers code, text, PDF, Word, Excel and PowerPoint, streaming results as they arrive; jumping to a location keeps a way back.
- Ctrl+Shift+F opens advanced search; Alt+Space brings up global quick search and can carry the keyword, scope and filters into the main window.
- The address bar completes paths and accepts relative paths; typing `cmd`, `powershell`, `pwsh` or `wt` opens a terminal in the current folder.
- The filter box above the list also matches pinyin: `bg` narrows the list to names such as 报告.

## Preview

- Press Space on a file: Markdown is laid out, code is highlighted, PDFs page, folders list their contents.
- CSV / TSV / XLSX as tables, JSON / XML as collapsible trees, Jupyter notebooks cell by cell.
- DOCX, EPUB and Office documents open without the matching software; archives show a directory tree with in-archive search.
- Video supports scrubbing, frame stepping and wheel zoom; GIF, animated WebP and APNG play.
- Pictures open in the immersive viewer with zoom and previous/next navigation; the icon grid can switch to a photo wall that keeps aspect ratios.
- SVG, PSD, AI, DWG thumbnails and fonts are supported too.

Settings → Quick Look → Supported formats lists every format and checks whether the HEIF / HEVC / AV1 / WebP system extensions are installed.

![Grouped view](docs/images/group.png)

## Organize

- Files copied or cut (Ctrl+C / Ctrl+X) collect in the staging tray at the bottom left across folders and tabs, then drop at the destination in one go; drops copy by default, Shift moves.
- Two staged files can be compared by location, time, size and content; text files offer side-by-side or unified diffs, intra-line highlighting, changes-only mode, whitespace and case options, and F7 / Shift+F7 navigation.
- Batch rename previews every result before it runs, supports find-and-replace, regular expressions, numbering and templates, and can be undone.
- Seven colour tags work in Luling and from the Explorer context menu, summarized in the sidebar.
- Two-folder comparison marks differing, missing and newer items; duplicate finding and folder-size statistics run in the background.
- Cloud files: in OneDrive-compatible sync folders, ask the assistant to keep an item on the device, free up space, or download an online-only file when needed.

![Staging tray](docs/images/tray.png)

## The assistant

Press **Ctrl+P**. The assistant can read the current folder and selection, and can find files, organize and rename, tag in bulk, find duplicates, inspect disk usage or change settings.

- Every change is presented as a plan and runs only after you confirm it; completed work can be undone. Cleanup suggestions arrive as a card with per-item checkboxes.
- Voice input is supported; conversations are saved with the window and continue after a restart.
- Settings store API keys per service, choose a default model and test the connection.
- External MCP servers can be attached as assistant tools; external AI applications such as Claude can also use Luling through MCP, with every step confirmed in Luling.

![The Luling assistant](docs/images/ai.png)

Model fees, availability and data-handling rules are set by the provider you configure; audio is uploaded only after you press the microphone and is not stored locally.

## Windows integration

- Set Luling as the default file manager and take over folder opening, Win+E and This PC; hold Shift to keep opening File Explorer. Everything can be switched off again.
- Explorer-window takeover for windows opened by other apps (experimental): a new window is hidden first and adopted once its selection is stable, avoiding flashes; the original closes only after the page and selection are shown, and tabbed windows are never closed by mistake.
- Open/save dialog takeover (experimental): apps using the standard dialogs show the Luling picker; turning the switch off restores the system dialog immediately.
- The context menu merges Explorer and Windows 11 modern entries, and built-in entries can be hidden.
- Optional start-to-tray, a configurable startup location, and a file-lock report that can end the owning process and retry.

## Appearance

Light, dark or follow-system, switchable from the title bar; accent colour, Mica / acrylic window effects, UI opacity and background blur are all adjustable.

Wallpapers accept GIF, WebP, APNG and videos, looping continuously. Text rendering offers automatic, sharp and smooth modes; row height is compact, standard or relaxed; sidebar sections can be reordered, collapsed and hidden.

![Settings](docs/images/settings.png)

## Download and install

| Edition | System | File |
| --- | --- | --- |
| Standard installer | Windows 10 / 11 x64 | `LulingSetup-0.6.3.exe` |
| Installer with all packs | Windows 10 / 11 x64 | `LulingSetup-0.6.3-full.exe` |
| Portable | Windows 10 / 11 x64 | `Luling-0.6.3-portable-win-x64.zip` |

The installer can register the **LulingIndex** service for instant whole-disk search; the full edition includes picture, RAW, archive, video and transcoding support. The portable build unzips and runs, includes the same packs, keeps settings and caches in the user data directory, and needs the installer for the index service.

Luling checks for updates on start and can also be checked manually in Settings → About & diagnostics. Manifests and installers try ghproxy.net, gh-proxy.com and GitHub in turn; every source must pass the signature and installer checks.

## Build

Use Windows x64 with the Visual Studio 2022 C++ tools (v143), CMake 3.25+ and Ninja; packaging additionally needs PowerShell 7.2+ and Python 3.

```powershell
# Configure and build the release (CMakePresets.json also has x64-debug / x64-release)
.\build_release.bat

# Run it
.\build\luling.exe

# Regression tests (registered by cmake/tests.cmake; scripts/build_release_ci.ps1 is the release gate)
pwsh ./scripts/run_tests.ps1
```

The stack is C++20, Win32, Direct2D and DirectComposition. Release scripts verify the pinned LumaText SDK (`cmake/lumatext-sdk.json` pins the manifest SHA-256) and fall back to DirectWrite when it is missing.

More: [Updates and releases](docs/automatic-updates.md) · [Windows compatibility](docs/windows-compatibility.md) · [Index storage and migration](docs/index-migration.md)

## Star history

[![Star History Chart](https://api.star-history.com/svg?repos=susu147226/fawn-bell&type=Date)](https://star-history.com/#susu147226/fawn-bell&Date)

## License and credits

This repository is **source-available proprietary software**, not an open-source project.

- Code, assets and documentation original to this project: copyright 云舒眠眠, under [LICENSE-luling.md](LICENSE-luling.md) (personal, non-commercial use; commercial use, redistribution, relicensing and removal of attribution are not permitted).
- This repository contains code derived from [Pulse](https://github.com/jimmgreen/pulse) v1.0.53, licensed under the [Apache License 2.0](LICENSE). Origin, modification notice and the third-party component list are in [NOTICE](NOTICE).
- Components under `third_party/` (SQLite, md4c, ib-pinyin-cpp, the LZMA SDK, PDFium, the LumaText SDK) are covered by their own bundled licenses, listed in NOTICE.
- Preview packs are not distributed with this repository; the app downloads them on demand, and their names and licence texts are shown in Settings › Quick Look › Supported formats.
