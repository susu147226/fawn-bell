# Luling (鹿铃)

**Browsing, search, previews and organizing — one workspace.**

A file manager for Windows with multi-window workspaces, whole-disk indexed search with pinyin matching, Space-bar Quick Look, the Luling assistant, animated wallpapers, and Windows integration you can switch on step by step.

[Download the latest release](https://github.com/susu147226/fawn-bell/releases/latest) · [0.6.0 release notes](docs/releases/0.6.0.md) · [All releases](https://github.com/susu147226/fawn-bell/releases) · [Report an issue](https://github.com/susu147226/fawn-bell/issues) · [简体中文](README.md)

> The current source version is **0.6.0**, for Windows 10 / Windows 11 x64. The UI ships in Simplified Chinese, Traditional Chinese and English, follows Windows by default, and can be changed in Settings → Display language.

![The Luling main window](docs/images/appearance.png)

## Turn frequently used folders into a workbench

- **Tabs and panes**: single, split left/right, split top/bottom, three panes and quad layouts (Ctrl+1/2/3/4). Every tab keeps its own folder, layout, view, sort and grouping.
- **Workspaces and smart views**: save a "source → project → delivery" set as a workspace, or ask the assistant to save the current folder's view, sort, grouping and filter as a smart view and restore it with one click.
- **Arrange several windows together**: Ctrl+N opens a new window; windows can be named and colour-marked. The window overview offers side by side, tiled, primary/secondary, stacked and merged layouts, and can undo an arrangement.
- **Panes can move out**: drag a pane out of a tab to make it a window; closed tabs and windows can be reopened.
- Windows, tabs, layouts and locations are restored on restart. The tab strip can live vertically in the sidebar (Ctrl+B).

![Tabs and colour marks](docs/images/tabs.png)

## See the material without opening every app

Select a file and press Space — no need to open the app that owns it:

- Markdown rendered as laid out, code with syntax highlighting, PDFs page by page, folders as a contents list.
- CSV / TSV / XLSX as tables; JSON / XML as collapsible trees; Jupyter notebooks cell by cell.
- DOCX, EPUB and Office documents readable without the matching software installed; archives as a directory tree with in-archive search.
- Video playback with scrubbing, frame stepping and wheel zoom; GIF, animated WebP and APNG all play.
- Pictures open in the immersive viewer, with zoom and previous/next navigation; the icon grid can switch to a photo wall that keeps each picture's aspect ratio.
- SVG, PSD, AI, DWG thumbnails and fonts are supported too.

Settings → Quick Look → Supported formats lists every previewable format and checks whether the HEIF / HEVC / AV1 / WebP system extensions are installed.

![Grouped view](docs/images/group.png)

## Once found, keep working

- **Whole-disk file-name search** runs on LulingIndex and updates as you type; scope it to the current folder or any folder you pick.
- **Pinyin works**: full pinyin, initials and polyphonic characters all match, so `sh` finds 品牌设计, 城市夜景 and 山湖晨雾, with matches highlighted.
- **Content search** covers text and code, PDF, Word, Excel, PowerPoint and more, streaming results as they arrive; opening a location keeps a way back to the results.
- **Advanced search** (Ctrl+Shift+F) filters by type, date and size; the **global quick search** (Alt+Space) is always one keystroke away and can hand results to the main window.
- The address bar completes absolute and relative paths; entering a file's full path and pressing Enter opens its folder with that file selected.
- Type `cmd`, `powershell`, `pwsh` or `wt` in the address bar to open a terminal in the current folder. The filter box matches pinyin too: `bg` narrows the list to names such as 报告.

## Give files an organization of their own

### Staging tray and text diff

Files you copy or cut (Ctrl+C / Ctrl+X) collect in the staging tray at the bottom left, so you can gather them across folders and tabs and drop them all at the destination at once. Drops copy by default; hold Shift to move.

With two files staged you can compare location, modified time, size and content; for text files "View differences" opens a diff window with side-by-side or unified views, intra-line highlighting, changes-only mode, whitespace and case options, and F7 / Shift+F7 navigation.

![Staging tray](docs/images/tray.png)

### Rename, tag and tidy up

- Batch rename previews every new name before executing; find and replace, regular expressions, numbering and templates are supported, and a completed batch can be undone.
- Seven colour labels mark files and folders, are summarized in the sidebar, and are also available from the Explorer context menu.
- Two-folder comparison marks items that differ, are missing or are newer; folder sizes are computed in the background.
- Duplicate finding and folder-size statistics help clean up material without handing every task to the assistant.

### Cloud files on demand

In OneDrive-compatible sync folders, see whether an item is online-only, local or pinned: keep it on the device, free up space, or download an online-only file when you need it. Ordinary browsing never pulls down an entire folder.

## The Luling assistant: a plan first, your confirmation after

Press **Ctrl+P** to open the assistant. It can see the current folder and selection, and can find files, prepare cleanup and batch-rename plans, tag in bulk, find duplicates, inspect disk usage or change settings from one sentence.

- Every change is listed in Luling first and waits for your confirmation; completed work can be undone. Cleanup suggestions arrive as a card with per-item checkboxes.
- Voice input is supported, and conversations are saved with the window so you can pick up after a restart.
- Settings store API keys and the default model per service, and can test the connection.
- External MCP servers can be attached as assistant tools; external AI apps such as Claude can also use Luling through MCP, with every step confirmed inside Luling.

![The Luling assistant](docs/images/ai.png)

Model fees, availability and data-handling rules are set by the provider you configure. Audio is uploaded only after you press the microphone and is not stored on this machine.

## Windows integration

- **Set Luling as the default file manager**: take over folder opening, Win+E and This PC; hold Shift to keep opening File Explorer. Everything can be switched off again.
- **Take over Explorer windows opened by other apps (experimental)**: a new window is hidden first and adopted once its selection is stable, avoiding flashes; the original window closes only after the page and selection are restored. Tabbed windows are never closed by mistake.
- **Open/save dialog takeover (experimental)**: apps that use the standard dialogs show the Luling picker instead; turning the switch off restores the system dialog immediately.
- The context menu merges Explorer and Windows 11 modern entries (VS Code, Windows Terminal, NanaZip and others), and built-in entries can be hidden.
- Optional start-to-tray, a configurable startup location, and a file-lock report that can end the owning process and retry.

## Appearance

Light, dark or follow-system, switchable from the title bar; accent colour, window effects (Mica, acrylic), UI opacity and background blur.

Wallpapers accept GIF, WebP, APNG and videos, looping continuously. Text rendering offers automatic, sharp and smooth modes; row height is compact, standard or relaxed; sidebar sections can be reordered, collapsed and hidden.

![Settings](docs/images/settings.png)

## Download, install and update

| Edition | System | File |
| --- | --- | --- |
| Standard installer (64-bit) | Windows 10 / Windows 11 | `LulingSetup-0.6.0.exe` |
| Installer with all packs (64-bit) | Windows 10 / Windows 11 | `LulingSetup-0.6.0-full.exe` |
| Portable (64-bit) | Windows 10 / Windows 11 | `Luling-0.6.0-portable-win-x64.zip` |

The installer can register the **LulingIndex** service for instant whole-disk search. The full edition previews pictures, RAW, archives, video and transcoding out of the box. The portable build unzips and runs, includes the same packs, keeps settings and caches in your user data directory, and needs the installer for the index service.

Luling checks for updates in the background; when one is available, the window offers to download and verify the installer. You can also check manually in Settings → About & diagnostics, or turn automatic checks off. Download and update manifests try ghproxy.net, gh-proxy.com and GitHub in turn; every source must pass the signature and installer checks.

## Building from source

Use Windows x64 with the Visual Studio 2022 C++ tools (v143), CMake 3.25+ and Ninja; release packaging additionally needs PowerShell 7.2+ and Python 3.

```powershell
# Configure and build the release (CMakePresets.json also has x64-debug / x64-release)
.\build_release.bat

# Run the result
.\build\luling.exe

# Regression tests (registered by cmake/tests.cmake; scripts/build_release_ci.ps1 is the equivalent release gate)
pwsh ./scripts/run_tests.ps1
```

The stack is C++20, Win32, Direct2D and DirectComposition; filesystem, index, preview and Shell work live in their own modules so nothing blocks the UI. Release scripts verify the pinned LumaText SDK (`cmake/lumatext-sdk.json` pins the manifest SHA-256) and fall back to DirectWrite when it is missing.

More: [Updates and releases](docs/automatic-updates.md) · [Windows compatibility](docs/windows-compatibility.md) · [Index storage and migration](docs/index-migration.md)

## Star history

[![Star History Chart](https://api.star-history.com/svg?repos=susu147226/fawn-bell&type=Date)](https://star-history.com/#susu147226/fawn-bell&Date)

## License and credits

This repository is **source-available proprietary software**, not an open-source project.

- Code, assets and documentation original to this project: copyright 云舒眠眠, under [LICENSE-luling.md](LICENSE-luling.md) (personal, non-commercial use; commercial use, redistribution, relicensing and removal of attribution are not permitted).
- This repository contains code derived from [Pulse](https://github.com/jimmgreen/pulse) v1.0.53, licensed under the [Apache License 2.0](LICENSE). Origin, modification notice and the third-party component list are in [NOTICE](NOTICE).
- Components under `third_party/` (SQLite, md4c, ib-pinyin-cpp, the LZMA SDK, PDFium, the LumaText SDK) are covered by their own bundled licenses, listed in NOTICE.
- Preview packs are not distributed with this repository; the app downloads them on demand, and their names and licence texts are shown in Settings › Quick Look › Supported formats.
