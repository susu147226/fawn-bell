// ai_tools_actions.cpp - find_actions / run_actions (ai_tools_actions.h),
// shaped after Pulse's assistant: run_actions takes {id, ...args} steps that
// run in order and stop at the first failure; find_actions looks up the rest
// of the catalog (id, title, args, current value, whether it can run now and
// the user's shortcut).
#include "ai_tools_actions.h"

#include "ai_tools.h"
#include "ai_tools_extra.h"
#include "ai_write.h"
#include "app_commands.h"
#include "app_internal.h"
#include "app_navigation.h"
#include "app_ops_ui.h"
#include "app_runtime.h"
#include "app_shortcuts.h"
#include "context_menu.h"
#include "entry_group.h"
#include "favorites_bar.h"
#include "pane_detach.h"
#include "places.h"
#include "shell_verbs.h"
#include "shortcut_map.h"
#include "vertical_tabs.h"
#include "window_factory.h"
#include "window_manager_ui.h"
#include "window_merge.h"
#include "window_overview_ui.h"
#include "../common/json_value.h"
#include "../common/localization.h"
#include "../common/path_utils.h"
#include "../fs/fs_enum.h"
#include "../index/filename_pinyin.h"
#include "../index/index_client.h"
#include "../ops/ops_manager.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <iterator>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace luling::app::ai {
namespace {

enum class Kind {
    Command,        // a fixed ShortcutCommand / MenuCmd row
    Layout,         // window.layout {layout, panes}
    NavGo,          // nav.go {path, pane}
    WindowNew,      // window.new {path}
    WindowMerge,    // window.merge
    WindowOverview, // window.overview
    ThisPc,         // nav.this_pc
    TabNew,         // tab.new {path}
    TabActivate,    // tab.activate {tab}
    TabToWindow,    // tab.to_window
    PaneToWindow,   // pane.to_window {pane}
    ViewMode,       // view.mode {view}
    ViewSort,       // view.sort {by, desc}
    ViewGroup,      // view.group {by}
    ViewFolders,    // view.folders {order}
    SidebarToggle,  // sidebar.toggle {show}
    FavbarToggle,   // favbar.toggle {show}
    DetailsToggle,  // details.toggle {show}
    SelectAll,      // select.all
    SelectClear,    // select.clear
    SelectItems,    // select.items {...}
    FileNewFolder,  // file.new_folder {name}
    FindDuplicates, // file.find_duplicates {folders?, prefer?}
    FileOrganize,   // file.organize {folder?, groups?/moves?}
    CloudKeep,      // cloud.keep {paths?}
    CloudFree,      // cloud.free {paths?}
    CloudDownload,  // preview.cloud_download {path?}
    SmartViewSave,  // smartview.save {name?}
    TagToggle,      // tag.toggle {tag}
    TagClear,       // tag.clear
    TagCreate,      // tag.create {name, color?}
    TagEdit,        // tag.edit {tag, name?, color?, group?}
    TagDelete,      // tag.delete {tag}
    TagGroup,       // tag.group {tag, group}
    FavAdd,         // fav.add {path?}
    QuickAccessPin, // quick_access.pin {path?, pinned?}
    RecentRemove,   // recent.remove {path?}
    TrayAdd,        // tray.add
    TrayRemove,     // tray.remove {batch?}
    TraySendTo,     // tray.send_to {dir, move?}
    TrayCompare,    // tray.compare
    TrayTextDiff,   // tray.text_diff
    TrayFindStale,  // tray.find_stale
    WindowClose,    // window.close
    WindowMaximize, // window.maximize
    WindowArrange,  // window.arrange {arrangement, all_monitors?}
    WindowActivate, // window.activate {window}
    PaneFocus,      // pane.focus {pane?}
    PaneMarkTarget, // pane.mark_target
    PreviewStep,    // preview.step {direction}
    SelectPattern,  // select.pattern {pattern, mode?}
    KeymapRead,     // keymap.read {command?}
    KeymapSet,      // keymap.set {command, key}
    ShellVerbs,     // shell.verbs {path?, ext?}
    ShellRunVerb,   // shell.run_verb {path, verb}
    SettingsRead,   // settings.read
    SettingsSet,    // settings.set {key, value}
    IndexStatus,    // index.status
};

struct ActionRow {
    const char* id;
    const wchar_t* zh;
    const wchar_t* en;
    const wchar_t* category;
    const wchar_t* args;       // the argument doc find_actions shows; may be empty
    const wchar_t* keywords;
    Kind kind;
    ShortcutCommand shortcut;  // Command rows with a shortcut
    int menu;                  // Command rows with a menu command
    const char* risk;          // "view" or "create"
};

// Pulse-style ids. Rows that take arguments say so in `args`.
const ActionRow kActions[] = {
    // 窗口与布局
    {"window.layout", L"设置窗格布局", L"Set the pane layout", L"窗口",
     L"{layout: single|side_by_side|stacked|three|four, panes: [folder per pane]}",
     L"布局 分屏 窗格 左右 上下 四格 layout pane split", Kind::Layout, ShortcutCommand::None, 0, "view"},
    {"window.new", L"新建窗口", L"New window", L"窗口", L"{path?}", L"窗口 新建 window new",
     Kind::WindowNew, ShortcutCommand::None, 0, "view"},
    {"window.merge", L"合并窗口", L"Merge windows", L"窗口", L"", L"窗口 合并 merge windows",
     Kind::WindowMerge, ShortcutCommand::None, 0, "view"},
    {"window.overview", L"窗口总览", L"Window overview", L"窗口", L"",
     L"窗口 总览 概览 切换 overview all windows", Kind::WindowOverview, ShortcutCommand::None, 0, "view"},
    {"window.close", L"关闭窗口", L"Close the window", L"窗口", L"",
     L"关闭 窗口 close window", Kind::WindowClose, ShortcutCommand::None, 0, "view"},
    {"window.maximize", L"最大化/还原窗口", L"Maximize or restore the window", L"窗口", L"",
     L"最大化 还原 窗口 maximize restore", Kind::WindowMaximize, ShortcutCommand::None, 0, "view"},
    {"window.reopen", L"重新打开关闭的窗口", L"Reopen the closed window", L"窗口", L"",
     L"重新 打开 关闭 恢复 reopen closed window", Kind::Command, ShortcutCommand::ReopenClosed,
     0, "view"},
    {"window.activate", L"切换到窗口", L"Switch to a window", L"窗口", L"{window: index}",
     L"切换 激活 窗口 activate switch window", Kind::WindowActivate, ShortcutCommand::None, 0, "view"},
    {"window.arrange", L"排列窗口", L"Arrange the windows", L"窗口",
     L"{arrangement: side_by_side|stacked|columns|tile|primary_secondary|cascade|primary_right|primary_top, all_monitors?}",
     L"排列 窗口 并排 叠放 arrange tile cascade", Kind::WindowArrange, ShortcutCommand::None, 0, "view"},

    // 导航
    {"nav.go", L"转到文件夹", L"Go to a folder", L"导航", L"{path, pane?}",
     L"跳转 打开 路径 文件夹 navigate open folder", Kind::NavGo, ShortcutCommand::None, 0, "view"},
    {"nav.open", L"打开选中项", L"Open the selection", L"导航", L"",
     L"打开 运行 选中 open run selection", Kind::Command, ShortcutCommand::Open, 0, "view"},
    {"nav.open_in_new_tab", L"在新标签页打开", L"Open in a new tab", L"导航", L"",
     L"打开 新标签 open new tab", Kind::Command, ShortcutCommand::None, CmdOpenInNewTab, "view"},
    {"nav.reveal", L"在所在文件夹中显示", L"Reveal in the containing folder", L"导航", L"",
     L"显示 定位 所在 文件夹 reveal locate", Kind::Command, ShortcutCommand::None, CmdOpenPath, "view"},
    {"nav.recent_changes", L"最近更改", L"Recent changes", L"导航", L"",
     L"最近 更改 变化 recent changes", Kind::Command, ShortcutCommand::None, CmdViewRecentChanges, "view"},
    {"nav.recycle_bin", L"打开回收站", L"Open the Recycle Bin", L"导航", L"",
     L"回收站 恢复 recycle bin restore", Kind::Command, ShortcutCommand::None, CmdOpenRecycle, "view"},
    {"recycle.restore", L"恢复回收站选中项", L"Restore the selected items", L"回收站", L"",
     L"回收站 恢复 restore recycle", Kind::Command, ShortcutCommand::None, CmdRestoreRecycle, "move"},
    {"recycle.empty", L"清空回收站", L"Empty the Recycle Bin", L"回收站", L"",
     L"回收站 清空 empty recycle", Kind::Command, ShortcutCommand::None, CmdEmptyRecycle, "delete"},
    {"nav.back", L"后退", L"Back", L"导航", L"", L"上一页 历史 返回 back history",
     Kind::Command, ShortcutCommand::Back, 0, "view"},
    {"nav.forward", L"前进", L"Forward", L"导航", L"", L"下一页 历史 往前 forward history",
     Kind::Command, ShortcutCommand::Forward, 0, "view"},
    {"nav.up", L"上一级", L"Up one level", L"导航", L"", L"父文件夹 上级 parent folder up",
     Kind::Command, ShortcutCommand::Up, 0, "view"},
    {"nav.refresh", L"刷新", L"Refresh", L"导航", L"", L"刷新 重新加载 reload refresh",
     Kind::Command, ShortcutCommand::Refresh, 0, "view"},
    {"nav.this_pc", L"打开此电脑", L"Open This PC", L"导航", L"",
     L"此电脑 我的电脑 磁盘 drives this pc", Kind::ThisPc, ShortcutCommand::None, 0, "view"},
    {"nav.recycle", L"打开回收站", L"Open the Recycle Bin", L"导航", L"",
     L"回收站 恢复 recycle bin restore", Kind::Command, ShortcutCommand::None, CmdOpenRecycle, "view"},

    // 标签页
    {"tab.new", L"新建标签页", L"New tab", L"标签页", L"{path?}", L"标签 新建 tab new",
     Kind::TabNew, ShortcutCommand::None, 0, "view"},
    {"tab.close", L"关闭标签页", L"Close tab", L"标签页", L"", L"标签 关闭 close tab",
     Kind::Command, ShortcutCommand::CloseTab, 0, "view"},
    {"tab.close_others", L"关闭其他标签页", L"Close other tabs", L"标签页", L"",
     L"标签 关闭 其他 close others", Kind::Command, ShortcutCommand::None, CmdTabCloseOthers, "view"},
    {"tab.duplicate", L"复制标签页", L"Duplicate the tab", L"标签页", L"",
     L"标签 复制 duplicate tab", Kind::Command, ShortcutCommand::None, CmdTabDuplicate, "view"},
    {"tab.pin", L"固定/取消固定标签页", L"Pin or unpin the tab", L"标签页", L"",
     L"标签 固定 pin tab", Kind::Command, ShortcutCommand::None, CmdTabPin, "view"},
    {"tab.rename", L"重命名标签页", L"Rename the tab", L"标签页", L"",
     L"标签 重命名 rename tab", Kind::Command, ShortcutCommand::None, CmdTabRename, "view"},
    {"tab.activate", L"切换标签页", L"Switch to a tab", L"标签页", L"{tab: index or title}",
     L"标签 切换 激活 tab switch activate", Kind::TabActivate, ShortcutCommand::None, 0, "view"},
    {"tab.to_window", L"把标签页移到新窗口", L"Move the tab to a new window", L"标签页", L"",
     L"标签 新窗口 移动 tab new window move", Kind::TabToWindow, ShortcutCommand::None, 0, "view"},
    {"pane.to_window", L"把窗格移到新窗口", L"Move a pane to a new window", L"窗口", L"{pane}",
     L"窗格 分屏 新窗口 pane new window detach", Kind::PaneToWindow, ShortcutCommand::None, 0, "view"},
    {"pane.focus", L"切换焦点窗格", L"Focus a pane", L"窗口", L"{pane?}",
     L"窗格 焦点 切换 focus pane", Kind::PaneFocus, ShortcutCommand::None, 0, "view"},
    {"pane.mark_target", L"标记目标窗格", L"Mark the target pane", L"窗口", L"",
     L"窗格 目标 标记 target pane mark", Kind::PaneMarkTarget, ShortcutCommand::None, 0, "view"},

    // 视图
    {"view.mode", L"切换视图模式", L"Change the view mode", L"视图",
     L"{view: extra_large_icons|large_icons|medium_icons|small_icons|list|details|tiles|content}",
     L"视图 详细 列表 图标 平铺 内容 view mode details list icons tiles content", Kind::ViewMode,
     ShortcutCommand::None, 0, "view"},
    {"view.photo_wall", L"照片墙", L"Photo wall", L"视图", L"",
     L"照片墙 图片网格 photo wall grid", Kind::Command, ShortcutCommand::None, CmdViewWall, "view"},
    {"view.sort", L"排序", L"Sort", L"视图", L"{by: name|modified|created|accessed|type|size|path, desc?}",
     L"排序 名称 修改 创建 类型 大小 路径 sort by", Kind::ViewSort, ShortcutCommand::None, 0, "view"},
    {"view.group", L"分组", L"Group", L"视图", L"{by: none|name|date|type|size|tag|location}",
     L"分组 名称 日期 类型 大小 标签 位置 group by", Kind::ViewGroup, ShortcutCommand::None, 0, "view"},
    {"view.folders", L"文件夹置顶方式", L"Where folders sort", L"视图", L"{order: top|follow|mixed}",
     L"文件夹 置顶 跟随 混排 folders first", Kind::ViewFolders, ShortcutCommand::None, 0, "view"},
    {"view.wall", L"照片墙", L"Photo wall", L"视图", L"",
     L"照片墙 图片网格 photo wall grid", Kind::Command, ShortcutCommand::None, CmdViewWall, "view"},
    {"view.columns", L"列布局", L"Column layout", L"视图", L"",
     L"列 布局 分栏 columns layout", Kind::Command, ShortcutCommand::None, CmdColumnLayout, "view"},
    {"view.apply_all", L"应用到所有文件夹", L"Apply this view to all folders", L"视图", L"",
     L"应用 所有 文件夹 默认 view default all folders", Kind::Command, ShortcutCommand::None,
     CmdApplyViewToAllFolders, "view"},
    {"view.filter", L"过滤", L"Filter", L"视图", L"",
     L"过滤 筛选 filter", Kind::Command, ShortcutCommand::Filter, 0, "view"},
    {"view.compare", L"开/关窗格比较", L"Toggle pane compare", L"视图", L"",
     L"比较 窗格 compare pane", Kind::Command, ShortcutCommand::None, CmdCompareToggle, "view"},

    // 面板
    {"sidebar.toggle", L"显示/隐藏侧边栏", L"Show or hide the sidebar", L"面板", L"{show?}",
     L"侧边栏 导航栏 sidebar", Kind::SidebarToggle, ShortcutCommand::None, 0, "view"},
    {"favbar.toggle", L"显示/隐藏收藏栏", L"Show or hide the favorites bar", L"面板", L"{show?}",
     L"收藏夹 收藏栏 favorites bar", Kind::FavbarToggle, ShortcutCommand::None, 0, "view"},
    {"details.toggle", L"显示/隐藏详细信息面板", L"Show or hide the details pane", L"面板", L"{show?}",
     L"详细信息 预览面板 details pane", Kind::DetailsToggle, ShortcutCommand::None, 0, "view"},
    {"panel.recent_changes", L"最近更改", L"Recent changes", L"面板", L"",
     L"最近 更改 变化 recent changes", Kind::Command, ShortcutCommand::None, CmdViewRecentChanges, "view"},
    {"tag.panel", L"标签面板", L"Tag panel", L"面板", L"", L"标签 面板 tag panel",
     Kind::Command, ShortcutCommand::None, CmdTags, "view"},
    {"tag.toggle", L"切换标签", L"Toggle a tag", L"标签", L"{tag}",
     L"标签 切换 标记 tag toggle", Kind::TagToggle, ShortcutCommand::None, 0, "organize"},
    {"tag.clear", L"清除选中项的标签", L"Clear tags on the selection", L"标签", L"",
     L"标签 清除 移除 clear tags", Kind::TagClear, ShortcutCommand::None, 0, "organize"},
    {"tag.create", L"新建标签", L"Create a tag", L"标签", L"{name, color?: #RRGGBB}",
     L"标签 新建 创建 create tag", Kind::TagCreate, ShortcutCommand::None, 0, "organize"},
    {"tag.edit", L"编辑标签", L"Edit a tag", L"标签", L"{tag, name?, color?, group?}",
     L"标签 编辑 重命名 颜色 分组 edit tag", Kind::TagEdit, ShortcutCommand::None, 0, "organize"},
    {"tag.delete", L"删除标签", L"Delete a tag", L"标签", L"{tag}",
     L"标签 删除 delete tag", Kind::TagDelete, ShortcutCommand::None, 0, "organize"},
    {"tag.group", L"设置标签分组", L"Set the tag group", L"标签", L"{tag, group}",
     L"标签 分组 组 group tag", Kind::TagGroup, ShortcutCommand::None, 0, "organize"},
    {"fav.add", L"添加到快速访问", L"Add to Quick Access", L"面板", L"",
     L"收藏 快速访问 钉住 添加 favorite quick access pin", Kind::Command, ShortcutCommand::None,
     CmdPinQuickAccess, "organize"},
    {"quick_access.pin", L"固定到快速访问", L"Pin to Quick Access", L"面板", L"",
     L"快速访问 钉住 pin quick access", Kind::Command, ShortcutCommand::None, CmdPinQuickAccess,
     "organize"},
    {"recent.remove", L"从最近使用中移除", L"Remove from recent", L"面板", L"",
     L"最近 移除 remove recent", Kind::Command, ShortcutCommand::None, CmdRemoveRecent, "organize"},
    {"workspace.pin", L"固定工作区分区", L"Pin the workspace section", L"面板", L"",
     L"工作区 固定 workspace pin", Kind::Command, ShortcutCommand::None, CmdPinWorkspace, "organize"},

    // 暂存托盘
    {"tray.add", L"加入暂存托盘", L"Add to the staging tray", L"暂存托盘", L"",
     L"暂存 托盘 收集 stage tray add", Kind::TrayAdd, ShortcutCommand::None, 0, "organize"},
    {"tray.remove", L"移出暂存托盘", L"Remove from the staging tray", L"暂存托盘", L"{batch?}",
     L"暂存 托盘 移出 移除 tray remove", Kind::TrayRemove, ShortcutCommand::None, 0, "organize"},
    {"tray.send_to", L"发送暂存项到文件夹", L"Send staged items to a folder", L"暂存托盘",
     L"{dir, move?}", L"暂存 托盘 发送 移动 tray send to", Kind::TraySendTo, ShortcutCommand::None,
     0, "move"},
    {"tray.compare", L"比较暂存项", L"Compare staged items", L"暂存托盘", L"",
     L"暂存 托盘 比较 compare tray", Kind::TrayCompare, ShortcutCommand::None, 0, "read"},
    {"tray.text_diff", L"文本对比", L"Text diff", L"暂存托盘", L"",
     L"暂存 托盘 文本 对比 diff text", Kind::TrayTextDiff, ShortcutCommand::None, 0, "view"},
    {"tray.find_stale", L"查找失效暂存项", L"Find stale staged items", L"暂存托盘", L"",
     L"暂存 托盘 失效 过期 stale tray", Kind::TrayFindStale, ShortcutCommand::None, 0, "view"},

    // 选择
    {"select.all", L"全选", L"Select all", L"选择", L"", L"全选 选择全部 select all", Kind::SelectAll,
     ShortcutCommand::None, 0, "view"},
    {"select.clear", L"取消选择", L"Clear the selection", L"选择", L"", L"取消 清除 选择 clear selection",
     Kind::SelectClear, ShortcutCommand::None, 0, "view"},
    {"select.invert", L"反选", L"Invert the selection", L"选择", L"", L"反选 反转 选择 invert selection",
     Kind::Command, ShortcutCommand::None, CmdInvertSelection, "view"},
    {"select.pattern", L"按通配符选择", L"Select by wildcard", L"选择", L"{pattern, mode?: replace|add|remove}",
     L"选择 通配符 模式 扩展名 wildcard pattern", Kind::SelectPattern, ShortcutCommand::None, 0,
     "view"},
    {"select.items", L"按条件选择", L"Select items by rules", L"选择",
     L"{name, extensions, type: folder|document|image|video|audio|archive|code, modified, size, items, tag, selected, mode: replace|add|remove}",
     L"选择 筛选 通配 扩展名 类型 日期 大小 select filter items", Kind::SelectItems, ShortcutCommand::None,
     0, "view"},

    // 编辑与文件
    {"edit.undo", L"撤销", L"Undo", L"编辑", L"", L"撤销 回退 undo", Kind::Command,
     ShortcutCommand::Undo, 0, "view"},
    {"file.rename", L"重命名", L"Rename", L"文件", L"", L"重命名 rename", Kind::Command,
     ShortcutCommand::Rename, 0, "view"},
    {"file.new_folder", L"新建文件夹", L"New folder", L"文件", L"{name}",
     L"新建 文件夹 创建 new folder create", Kind::FileNewFolder, ShortcutCommand::None, 0, "create"},
    {"clip.copy", L"复制", L"Copy", L"编辑", L"", L"复制 剪贴板 copy clipboard", Kind::Command,
     ShortcutCommand::Copy, 0, "view"},
    {"clip.cut", L"剪切", L"Cut", L"编辑", L"", L"剪切 剪贴板 cut clipboard", Kind::Command,
     ShortcutCommand::Cut, 0, "view"},

    // 文件操作（Pulse ids）
    {"file.copy", L"复制", L"Copy", L"文件", L"", L"复制 剪贴板 copy clipboard",
     Kind::Command, ShortcutCommand::Copy, 0, "organize"},
    {"file.cut", L"剪切", L"Cut", L"文件", L"", L"剪切 剪贴板 cut clipboard",
     Kind::Command, ShortcutCommand::Cut, 0, "organize"},
    {"file.paste", L"粘贴", L"Paste", L"文件", L"", L"粘贴 剪贴板 paste clipboard",
     Kind::Command, ShortcutCommand::Paste, 0, "move"},
    {"file.copy_path", L"复制路径", L"Copy the path", L"文件", L"", L"复制 路径 copy path",
     Kind::Command, ShortcutCommand::CopyPath, 0, "organize"},
    {"file.new_file", L"新建文件", L"New file", L"文件", L"",
     L"新建 文件 文本 new file text", Kind::Command, ShortcutCommand::None, CmdNewTextFile, "create"},
    {"file.copy_to", L"复制到目标窗格", L"Copy to the target pane", L"文件", L"",
     L"复制 目标 窗格 copy to target pane", Kind::Command, ShortcutCommand::None, CmdCopyToTarget,
     "move"},
    {"file.move_to", L"移动到目标窗格", L"Move to the target pane", L"文件", L"",
     L"移动 目标 窗格 move to target pane", Kind::Command, ShortcutCommand::None, CmdMoveToTarget,
     "move"},
    {"file.delete_permanent", L"永久删除", L"Delete permanently", L"文件", L"",
     L"永久 删除 彻底 delete permanent", Kind::Command, ShortcutCommand::DeletePermanent, 0, "delete"},
    {"file.recycle", L"删除到回收站", L"Delete to the Recycle Bin", L"文件", L"",
     L"删除 回收站 delete recycle", Kind::Command, ShortcutCommand::Delete, 0, "delete"},
    {"file.batch_rename", L"批量重命名", L"Batch rename", L"文件", L"",
     L"批量 重命名 batch rename", Kind::Command, ShortcutCommand::None, CmdBatchRename, "view"},
    {"file.group_into_folder", L"合并到文件夹", L"Group into a folder", L"文件", L"",
     L"合并 文件夹 group into folder", Kind::Command, ShortcutCommand::None, CmdGroupIntoFolder, "move"},
    {"file.dissolve", L"解散文件夹", L"Dissolve the folder", L"文件", L"",
     L"解散 文件夹 dissolve folder", Kind::Command, ShortcutCommand::None, CmdDissolveFolder, "move"},
    {"file.zip", L"压缩为 ZIP", L"Compress to ZIP", L"文件", L"",
     L"压缩 zip 打包 compress archive", Kind::Command, ShortcutCommand::None, CmdCompressZip, "create"},
    {"file.compute_size", L"计算文件夹大小", L"Compute folder size", L"文件", L"",
     L"计算 大小 文件夹 size compute", Kind::Command, ShortcutCommand::None, CmdDetailsComputeSize,
     "read"},
    {"file.properties", L"属性", L"Properties", L"文件", L"", L"属性 properties",
     Kind::Command, ShortcutCommand::Properties, 0, "view"},
    {"file.terminal", L"在终端中打开", L"Open in a terminal", L"文件", L"",
     L"终端 命令行 terminal shell", Kind::Command, ShortcutCommand::None, CmdOpenTerminal, "view"},
    {"file.context_menu", L"打开右键菜单", L"Open the context menu", L"文件", L"",
     L"右键 菜单 context menu shell", Kind::Command, ShortcutCommand::None, CmdDetailsShellMenu,
     "view"},
    {"file.find_duplicates", L"查找重复文件", L"Find duplicate files", L"文件",
     L"{folders?, prefer?: oldest|newest}", L"重复 文件 副本 查重 duplicate",
     Kind::FindDuplicates, ShortcutCommand::None, 0, "read"},
    {"file.organize", L"按计划整理文件", L"Organize files by a plan", L"文件",
     L"{folder?, groups?: [{name, items}], moves?: [{item, dest}]}",
     L"整理 移动 分组 organize move", Kind::FileOrganize, ShortcutCommand::None, 0, "move"},
    {"cloud.keep", L"始终保留在此设备上", L"Always keep on this device", L"云文件", L"{paths?}",
     L"云 保留 下载 脱机 cloud keep", Kind::CloudKeep, ShortcutCommand::None, 0, "system"},
    {"cloud.free", L"释放空间（仅在线可用）", L"Free up space", L"云文件", L"{paths?}",
     L"云 释放 空间 在线 cloud free", Kind::CloudFree, ShortcutCommand::None, 0, "system"},
    {"preview.cloud_download", L"下载云文件", L"Download the cloud file", L"预览", L"{path?}",
     L"云 下载 脱机 预览 cloud download", Kind::CloudDownload, ShortcutCommand::None, 0,
     "system"},
    {"smartview.save", L"保存智能视图", L"Save a smart view", L"视图", L"{name?}",
     L"智能 视图 保存 筛选 排序 smart view save", Kind::SmartViewSave, ShortcutCommand::None,
     0, "organize"},

    // 比较
    {"compare.side_by_side", L"并排比较两个文件夹", L"Compare two folders side by side", L"文件", L"",
     L"比较 并排 文件夹 compare folders", Kind::Command, ShortcutCommand::None, CmdCompareSideBySide, "view"},
    {"compare.toggle", L"开/关窗格比较", L"Toggle pane compare", L"文件", L"",
     L"比较 窗格 compare pane", Kind::Command, ShortcutCommand::None, CmdCompareToggle, "view"},
    {"compare.diff_only", L"只显示差异", L"Differences only", L"文件", L"",
     L"比较 差异 compare diff", Kind::Command, ShortcutCommand::None, CmdCompareDiffOnly, "view"},

    // 工具
    {"tool.command_bar", L"命令栏", L"Command bar", L"工具", L"", L"命令 输入 command bar palette",
     Kind::Command, ShortcutCommand::CommandBar, 0, "view"},
    {"tool.address_bar", L"地址栏", L"Address bar", L"工具", L"", L"地址 路径 address bar",
     Kind::Command, ShortcutCommand::AddressBar, 0, "view"},
    {"tool.search", L"搜索", L"Search", L"工具", L"", L"搜索 查找 search find", Kind::Command,
     ShortcutCommand::Search, 0, "view"},
    {"tool.advanced_search", L"高级搜索", L"Advanced search", L"工具", L"",
     L"高级 搜索 筛选 advanced search filter", Kind::Command, ShortcutCommand::AdvancedSearch, 0, "view"},
    {"tool.batch_rename", L"批量重命名", L"Batch rename", L"工具", L"", L"批量 重命名 batch rename",
     Kind::Command, ShortcutCommand::BatchRename, 0, "view"},
    {"tool.quick_preview", L"快速预览", L"Quick preview", L"工具", L"",
     L"预览 查看 preview quick look", Kind::Command, ShortcutCommand::QuickPreview, 0, "view"},
    {"tool.properties", L"属性", L"Properties", L"工具", L"", L"属性 properties", Kind::Command,
     ShortcutCommand::Properties, 0, "view"},
    {"tool.copy_path", L"复制路径", L"Copy the path", L"工具", L"", L"复制 路径 copy path",
     Kind::Command, ShortcutCommand::CopyPath, 0, "view"},
    {"tool.ai_assistant", L"显示/隐藏鹿铃助手", L"Toggle the Luling assistant", L"工具", L"",
     L"助手 ai assistant chat", Kind::Command, ShortcutCommand::AiAssistant, 0, "view"},
    {"tool.customize_toolbar", L"自定义工具栏", L"Customize the toolbar", L"工具", L"",
     L"工具栏 自定义 toolbar customize", Kind::Command, ShortcutCommand::CustomizeToolbar, 0, "view"},
    {"tool.settings", L"设置", L"Settings", L"工具", L"", L"设置 选项 preferences settings",
     Kind::Command, ShortcutCommand::None, CmdSettings, "view"},
    {"tool.shortcut_help", L"快捷键说明", L"Keyboard shortcuts", L"工具", L"",
     L"快捷键 帮助 shortcuts help", Kind::Command, ShortcutCommand::None, CmdShortcutHelp, "view"},

    // 应用、设置与搜索（Pulse ids）
    {"app.settings_page", L"打开设置", L"Open Settings", L"应用", L"",
     L"设置 选项 preferences settings", Kind::Command, ShortcutCommand::None, CmdSettings, "view"},
    {"app.shortcut_help", L"快捷键说明", L"Keyboard shortcuts", L"应用", L"",
     L"快捷键 帮助 shortcuts help", Kind::Command, ShortcutCommand::None, CmdShortcutHelp, "view"},
    {"app.exit", L"退出鹿铃", L"Quit Luling", L"应用", L"", L"退出 关闭 quit exit",
     Kind::Command, ShortcutCommand::None, CmdExitLuling, "user"},
    {"toolbar.customize", L"自定义工具栏", L"Customize the toolbar", L"应用", L"",
     L"工具栏 自定义 toolbar customize", Kind::Command, ShortcutCommand::None, CmdCustomizeToolbar,
     "view"},
    {"search.open", L"搜索", L"Search", L"搜索", L"", L"搜索 查找 search find",
     Kind::Command, ShortcutCommand::Search, 0, "view"},
    {"search.advanced", L"高级搜索", L"Advanced search", L"搜索", L"",
     L"高级 搜索 筛选 advanced search", Kind::Command, ShortcutCommand::None, CmdAdvancedSearch, "view"},
    {"search.project", L"项目内搜索", L"Search the project", L"搜索", L"",
     L"项目 搜索 project search", Kind::Command, ShortcutCommand::Project, 0, "view"},
    {"preview.toggle", L"快速预览", L"Quick preview", L"预览", L"",
     L"预览 查看 preview quick look", Kind::Command, ShortcutCommand::QuickPreview, 0, "view"},
    {"preview.step", L"预览上一项/下一项", L"Step the preview", L"预览", L"{direction: next|prev}",
     L"预览 切换 上一项 下一项 preview next previous", Kind::PreviewStep, ShortcutCommand::None,
     0, "view"},
    {"settings.read", L"读取设置", L"Read the settings", L"设置", L"",
     L"设置 读取 选项 preferences read settings", Kind::SettingsRead, ShortcutCommand::None, 0,
     "read"},
    {"settings.set", L"修改设置", L"Change a setting", L"设置", L"{key, value}",
     L"设置 修改 主题 语言 行高 settings set theme language", Kind::SettingsSet,
     ShortcutCommand::None, 0, "view"},
    {"keymap.read", L"读取快捷键", L"Read the shortcuts", L"快捷键", L"{command?}",
     L"快捷键 读取 绑定 keymap read shortcut", Kind::KeymapRead, ShortcutCommand::None, 0, "read"},
    {"keymap.set", L"设置快捷键", L"Set a shortcut", L"快捷键", L"{command, key}",
     L"快捷键 设置 绑定 修改 keymap set bind", Kind::KeymapSet, ShortcutCommand::None, 0, "organize"},
    {"shell.verbs", L"列出 Shell 动词", L"List Shell verbs", L"Shell", L"{path?, ext?}",
     L"shell 动词 右键 菜单 verbs context", Kind::ShellVerbs, ShortcutCommand::None, 0, "read"},
    {"shell.run_verb", L"运行 Shell 动词", L"Run a Shell verb", L"Shell", L"{path, verb}",
     L"shell 动词 运行 打开方式 verbs run", Kind::ShellRunVerb, ShortcutCommand::None, 0,
     "external"},
    {"index.install_full", L"安装完整索引", L"Install the full index", L"搜索", L"",
     L"索引 安装 完整 index install full", Kind::Command, ShortcutCommand::None, CmdInstallFullIndex,
     "system"},
    {"index.status", L"索引状态", L"Index status", L"搜索", L"",
     L"索引 状态 进度 index status progress", Kind::IndexStatus, ShortcutCommand::None, 0, "read"},

    // 磁盘与网络
    {"drive.eject", L"弹出磁盘", L"Eject the drive", L"磁盘", L"",
     L"弹出 磁盘 光驱 usb eject drive", Kind::Command, ShortcutCommand::None, CmdEjectDrive, "system"},
    {"drive.disconnect", L"断开网络驱动器", L"Disconnect the network drive", L"磁盘", L"",
     L"断开 网络 驱动器 disconnect drive", Kind::Command, ShortcutCommand::None, CmdDisconnectDrive,
     "system"},
    {"drive.unlock", L"解锁 BitLocker 驱动器", L"Unlock the BitLocker drive", L"磁盘", L"",
     L"解锁 bitlocker 加密 unlock", Kind::Command, ShortcutCommand::None, CmdUnlockDrive, "user"},
    {"net.map_drive", L"映射网络驱动器", L"Map a network drive", L"网络", L"",
     L"映射 网络 驱动器 map network drive", Kind::Command, ShortcutCommand::None, CmdMapNetworkDrive,
     "system"},
    {"net.unpin", L"取消固定网络位置", L"Unpin the network location", L"网络", L"",
     L"网络 取消 固定 unpin network", Kind::Command, ShortcutCommand::None, CmdUnpinNetwork,
     "organize"},
};

std::wstring Lower(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

bool SameNoCase(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(),
                                static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

std::wstring JoinLeaf(const std::wstring& folder, const std::wstring& name) {
    if (folder.empty()) return name;
    if (folder.back() == L'\\' || folder.back() == L'/') return folder + name;
    return folder + L"\\" + name;
}

const ActionRow* FindRow(const std::string& id) {
    for (const ActionRow& row : kActions)
        if (id == row.id) return &row;
    return nullptr;
}

std::wstring RowTitle(const ActionRow& row) { return l10n::Pick(row.zh, row.en); }

std::wstring CategoryTitle(const ActionRow& row) {
    const wchar_t* zh = row.category;
    const wchar_t* en = zh;
    if (wcscmp(zh, L"窗口") == 0) en = L"Windows";
    else if (wcscmp(zh, L"导航") == 0) en = L"Navigation";
    else if (wcscmp(zh, L"标签页") == 0) en = L"Tabs";
    else if (wcscmp(zh, L"视图") == 0) en = L"View";
    else if (wcscmp(zh, L"面板") == 0) en = L"Panels";
    else if (wcscmp(zh, L"选择") == 0) en = L"Selection";
    else if (wcscmp(zh, L"编辑") == 0) en = L"Edit";
    else if (wcscmp(zh, L"文件") == 0) en = L"Files";
    else if (wcscmp(zh, L"工具") == 0) en = L"Tools";
    return l10n::Pick(zh, en);
}

std::wstring ShortcutText(const AppState& s, ShortcutCommand command) {
    if (command == ShortcutCommand::None) return {};
    const std::vector<ShortcutChord> chords = EffectiveShortcuts(s.appPrefs.shortcut_bindings, command);
    return chords.empty() ? std::wstring() : DescribeShortcut(chords.front());
}

const char* ViewName(ui::ViewMode mode) {
    switch (mode) {
    case ui::ViewMode::ExtraLargeIcons: return "extra_large_icons";
    case ui::ViewMode::LargeIcons: return "large_icons";
    case ui::ViewMode::MediumIcons: return "medium_icons";
    case ui::ViewMode::SmallIcons: return "small_icons";
    case ui::ViewMode::List: return "list";
    case ui::ViewMode::Tiles: return "tiles";
    case ui::ViewMode::Content: return "content";
    default: return "details";
    }
}

const char* SortName(ui::SortColumn col) {
    switch (col) {
    case ui::SortColumn::Mtime: return "modified";
    case ui::SortColumn::Type: return "type";
    case ui::SortColumn::Size: return "size";
    case ui::SortColumn::Path: return "path";
    case ui::SortColumn::Created: return "created";
    case ui::SortColumn::Accessed: return "accessed";
    default: return "name";
    }
}

const char* GroupName(int group_by) {
    switch (GroupByFromInt(group_by)) {
    case GroupBy::Name: return "name";
    case GroupBy::Date: return "date";
    case GroupBy::Type: return "type";
    case GroupBy::Size: return "size";
    case GroupBy::Tag: return "tag";
    case GroupBy::Location: return "location";
    default: return "none";
    }
}

const char* LayoutName(LayoutPreset preset) {
    switch (preset) {
    case LayoutPreset::TwoVertical: return "side_by_side";
    case LayoutPreset::TwoHorizontal: return "stacked";
    case LayoutPreset::Three: return "three";
    case LayoutPreset::FourGrid: return "four";
    default: return "single";
    }
}

LayoutTab* ActiveLayout(AppState& s) { return s.window_tabs.Active(); }

app::Pane* PaneAt(AppState& s, int pane_1based) {
    LayoutTab* layout = ActiveLayout(s);
    if (!layout) return s.pane;
    if (pane_1based <= 0) return s.pane;
    const size_t index = static_cast<size_t>(pane_1based - 1);
    if (index < layout->panes.size()) return layout->panes[index].get();
    return nullptr;
}

// Focus the step's pane (1-based, screen order); the focused one without it.
app::Pane* FocusPaneArg(AppState& s, const json::Value& act) {
    const json::Value* pane = act.find("pane");
    if (!pane) return s.pane;
    int64_t n = 0;
    if (!pane->get_int(n, 1, 8)) return s.pane;
    app::Pane* target = PaneAt(s, static_cast<int>(n));
    if (target) FocusPane(s, target);
    return target;
}

std::wstring ResolvedPath(const std::string& raw, bool& ok) {
    std::wstring path;
    ok = ResolveFolderPath(json::Wide(raw), path);
    return ok ? path : std::wstring();
}

std::vector<std::wstring> SelectedPaths(AppState& s) {
    app::Tab* tab = ActiveTab(s);
    return tab ? SelectedFullPaths(*tab) : std::vector<std::wstring>{};
}

std::wstring CurrentFolderPath(AppState& s) {
    const app::Tab* tab = ActiveTab(s);
    return tab ? tab->current_path : std::wstring();
}

// "#RRGGBB" or "RRGGBB"; leaves `rgb` alone when the argument is absent.
bool ParseRgbArg(const json::Value& act, uint32_t& rgb) {
    const std::string text = act.get_string("color");
    if (text.empty()) return true;
    std::string hex = text;
    if (hex[0] == '#') hex.erase(hex.begin());
    if (hex.size() != 6) return false;
    char* end = nullptr;
    const unsigned long value = std::strtoul(hex.c_str(), &end, 16);
    if (!end || *end != '\0') return false;
    rgb = static_cast<uint32_t>(value) & 0xFFFFFFu;
    return true;
}

app::TagId ResolveTagArg(AppState& s, const json::Value& act) {
    return s.places.ResolveTagRef(json::Wide(act.get_string("tag")));
}

bool WildcardMatch(const std::wstring& text, const std::wstring& pattern) {
    size_t t = 0, p = 0, star = std::wstring::npos, match = 0;
    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == L'?' || pattern[p] == text[t])) {
            ++t;
            ++p;
        } else if (p < pattern.size() && pattern[p] == L'*') {
            star = p++;
            match = t;
        } else if (star != std::wstring::npos) {
            p = star + 1;
            t = ++match;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == L'*') ++p;
    return p == pattern.size();
}

struct ShortcutNameRow {
    const wchar_t* name;
    ShortcutCommand command;
};

constexpr ShortcutNameRow kShortcutNames[] = {
    {L"copy", ShortcutCommand::Copy},
    {L"cut", ShortcutCommand::Cut},
    {L"paste", ShortcutCommand::Paste},
    {L"undo", ShortcutCommand::Undo},
    {L"rename", ShortcutCommand::Rename},
    {L"delete", ShortcutCommand::Delete},
    {L"delete_permanent", ShortcutCommand::DeletePermanent},
    {L"refresh", ShortcutCommand::Refresh},
    {L"new_folder", ShortcutCommand::NewFolder},
    {L"quick_preview", ShortcutCommand::QuickPreview},
    {L"open", ShortcutCommand::Open},
    {L"back", ShortcutCommand::Back},
    {L"forward", ShortcutCommand::Forward},
    {L"up", ShortcutCommand::Up},
    {L"properties", ShortcutCommand::Properties},
    {L"filter", ShortcutCommand::Filter},
    {L"address_bar", ShortcutCommand::AddressBar},
    {L"select_all", ShortcutCommand::SelectAll},
    {L"new_tab", ShortcutCommand::NewTab},
    {L"close_tab", ShortcutCommand::CloseTab},
    {L"new_window", ShortcutCommand::NewWindow},
    {L"merge_windows", ShortcutCommand::MergeWindows},
    {L"sidebar", ShortcutCommand::Sidebar},
    {L"search", ShortcutCommand::Search},
    {L"command_bar", ShortcutCommand::CommandBar},
    {L"project", ShortcutCommand::Project},
    {L"advanced_search", ShortcutCommand::AdvancedSearch},
    {L"select_pattern", ShortcutCommand::SelectPattern},
    {L"invert_selection", ShortcutCommand::InvertSelection},
    {L"batch_rename", ShortcutCommand::BatchRename},
    {L"copy_path", ShortcutCommand::CopyPath},
    {L"ai_assistant", ShortcutCommand::AiAssistant},
    {L"layout_single", ShortcutCommand::LayoutSingle},
    {L"layout_two_vertical", ShortcutCommand::LayoutTwoVertical},
    {L"layout_three", ShortcutCommand::LayoutThree},
    {L"layout_four", ShortcutCommand::LayoutFour},
    {L"customize_toolbar", ShortcutCommand::CustomizeToolbar},
    {L"favorites_bar", ShortcutCommand::FavoritesBar},
    {L"reopen_closed", ShortcutCommand::ReopenClosed},
};

ShortcutCommand ShortcutFromName(const std::wstring& raw) {
    const std::wstring name = Lower(raw);
    for (const ShortcutNameRow& row : kShortcutNames)
        if (name == row.name) return row.command;
    return ShortcutCommand::None;
}

const wchar_t* ShortcutNameOf(ShortcutCommand command) {
    for (const ShortcutNameRow& row : kShortcutNames)
        if (row.command == command) return row.name;
    return L"";
}

bool ParseChordText(const std::wstring& raw, ShortcutChord& chord) {
    chord = {};
    std::wstring key;
    size_t start = 0;
    while (start <= raw.size()) {
        const size_t plus = raw.find(L'+', start);
        std::wstring part =
            raw.substr(start, plus == std::wstring::npos ? std::wstring::npos : plus - start);
        const size_t first = part.find_first_not_of(L" \t");
        const size_t last = part.find_last_not_of(L" \t");
        part = first == std::wstring::npos ? std::wstring()
                                           : part.substr(first, last - first + 1);
        if (part.empty()) return false;
        const std::wstring lower = Lower(part);
        if (lower == L"ctrl" || lower == L"control") chord.mods |= kShortcutCtrl;
        else if (lower == L"shift") chord.mods |= kShortcutShift;
        else if (lower == L"alt") chord.mods |= kShortcutAlt;
        else if (!key.empty()) return false;
        else key = part;
        if (plus == std::wstring::npos) break;
        start = plus + 1;
    }
    if (key.empty()) return false;
    const std::wstring lower = Lower(key);
    if (lower.size() == 1) {
        const wchar_t c = lower[0];
        if (c >= L'a' && c <= L'z') chord.vk = static_cast<uint32_t>(L'A' + (c - L'a'));
        else if (c >= L'0' && c <= L'9') chord.vk = static_cast<uint32_t>(c);
        else {
            const SHORT scan = VkKeyScanW(c);
            if (scan == -1) return false;
            chord.vk = static_cast<uint32_t>(scan & 0xFF);
        }
    } else if (lower.size() >= 2 && lower[0] == L'f' &&
               std::all_of(lower.begin() + 1, lower.end(),
                           [](wchar_t c) { return c >= L'0' && c <= L'9'; })) {
        const int n = _wtoi(lower.c_str() + 1);
        if (n < 1 || n > 24) return false;
        chord.vk = static_cast<uint32_t>(VK_F1 + n - 1);
    } else if (lower == L"space") chord.vk = VK_SPACE;
    else if (lower == L"tab") chord.vk = VK_TAB;
    else if (lower == L"enter" || lower == L"return") chord.vk = VK_RETURN;
    else if (lower == L"escape" || lower == L"esc") chord.vk = VK_ESCAPE;
    else if (lower == L"backspace") chord.vk = VK_BACK;
    else if (lower == L"delete" || lower == L"del") chord.vk = VK_DELETE;
    else if (lower == L"insert" || lower == L"ins") chord.vk = VK_INSERT;
    else if (lower == L"home") chord.vk = VK_HOME;
    else if (lower == L"end") chord.vk = VK_END;
    else if (lower == L"pageup" || lower == L"page_up") chord.vk = VK_PRIOR;
    else if (lower == L"pagedown" || lower == L"page_down") chord.vk = VK_NEXT;
    else if (lower == L"left") chord.vk = VK_LEFT;
    else if (lower == L"right") chord.vk = VK_RIGHT;
    else if (lower == L"up") chord.vk = VK_UP;
    else if (lower == L"down") chord.vk = VK_DOWN;
    else return false;
    return IsBindableShortcutKey(chord.vk);
}

bool RunViewMode(AppState& s, const json::Value& act, std::wstring& error) {
    const std::string view = act.get_string("view");
    ui::ViewMode mode;
    if (view == "extra_large_icons") mode = ui::ViewMode::ExtraLargeIcons;
    else if (view == "large_icons") mode = ui::ViewMode::LargeIcons;
    else if (view == "medium_icons") mode = ui::ViewMode::MediumIcons;
    else if (view == "small_icons") mode = ui::ViewMode::SmallIcons;
    else if (view == "list") mode = ui::ViewMode::List;
    else if (view == "details") mode = ui::ViewMode::Details;
    else if (view == "tiles") mode = ui::ViewMode::Tiles;
    else if (view == "content") mode = ui::ViewMode::Content;
    else {
        error = L"unknown view (extra_large_icons, large_icons, medium_icons, small_icons, list, "
                L"details, tiles, content)";
        return false;
    }
    if (!FocusPaneArg(s, act)) {
        error = L"no such pane";
        return false;
    }
    SetViewMode(s, mode);
    return true;
}

bool RunViewSort(AppState& s, const json::Value& act, std::wstring& error) {
    const std::string by = act.get_string("by");
    ui::SortColumn col;
    if (by == "name") col = ui::SortColumn::Name;
    else if (by == "modified") col = ui::SortColumn::Mtime;
    else if (by == "created") col = ui::SortColumn::Created;
    else if (by == "accessed") col = ui::SortColumn::Accessed;
    else if (by == "type") col = ui::SortColumn::Type;
    else if (by == "size") col = ui::SortColumn::Size;
    else if (by == "path") col = ui::SortColumn::Path;
    else {
        error = L"unknown sort column (name, modified, created, accessed, type, size, path)";
        return false;
    }
    if (!FocusPaneArg(s, act)) {
        error = L"no such pane";
        return false;
    }
    SetSort(s, col, act.get_bool("desc", false) ? ui::SortDirection::Desc : ui::SortDirection::Asc);
    return true;
}

bool RunViewGroup(AppState& s, const json::Value& act, std::wstring& error) {
    const std::string by = act.get_string("by");
    int cmd = 0;
    if (by == "none") cmd = CmdGroupNone;
    else if (by == "name") cmd = CmdGroupName;
    else if (by == "date") cmd = CmdGroupDate;
    else if (by == "type") cmd = CmdGroupType;
    else if (by == "size") cmd = CmdGroupSize;
    else if (by == "tag") cmd = CmdGroupTag;
    else if (by == "location") cmd = CmdGroupLocation;
    else {
        error = L"unknown grouping (none, name, date, type, size, tag, location)";
        return false;
    }
    DispatchMenuCommand(s, cmd);
    return true;
}

bool RunLayout(AppState& s, const json::Value& act, std::wstring& error) {
    const std::string layout = act.get_string("layout");
    LayoutPreset preset;
    if (layout == "single") preset = LayoutPreset::Single;
    else if (layout == "side_by_side") preset = LayoutPreset::TwoVertical;
    else if (layout == "stacked") preset = LayoutPreset::TwoHorizontal;
    else if (layout == "three") preset = LayoutPreset::Three;
    else if (layout == "four") preset = LayoutPreset::FourGrid;
    else {
        error = L"unknown layout (single, side_by_side, stacked, three, four)";
        return false;
    }
    ApplyLayoutPreset(s, preset);
    // panes: one folder per pane, left or top first; "" leaves the pane as is.
    const json::Value* panes = act.find("panes");
    if (panes && panes->is_array()) {
        for (size_t i = 0; i < panes->size(); ++i) {
            const std::wstring raw = json::Wide(panes->at(i).as_string());
            if (raw.empty()) continue;
            app::Pane* pane = PaneAt(s, static_cast<int>(i) + 1);
            if (!pane) continue;
            bool ok = false;
            const std::wstring path = ResolvedPath(json::Utf8(raw), ok);
            if (!ok) {
                error = L"pane " + std::to_wstring(i + 1) + L": not a folder path";
                return false;
            }
            FocusPane(s, pane);
            NavigateTo(s, path);
        }
    }
    return true;
}

bool RunNavGo(AppState& s, const json::Value& act, std::wstring& error) {
    bool ok = false;
    const std::wstring path = ResolvedPath(act.get_string("path"), ok);
    if (!ok) {
        error = L"not a folder path";
        return false;
    }
    if (!FocusPaneArg(s, act)) {
        error = L"no such pane";
        return false;
    }
    NavigateTo(s, path);
    return true;
}

bool RunTabNew(AppState& s, const json::Value& act, std::wstring& error) {
    const std::string raw = act.get_string("path");
    if (raw.empty()) {
        OpenNewTab(s);
        return true;
    }
    bool ok = false;
    const std::wstring path = ResolvedPath(raw, ok);
    if (!ok) {
        error = L"not a folder path";
        return false;
    }
    NewTab(s, path);
    return true;
}

bool RunTabActivate(AppState& s, const json::Value& act, std::wstring& error) {
    const std::wstring want = json::Wide(act.get_string("tab"));
    if (want.empty()) {
        error = L"tab.activate needs the tab index or title";
        return false;
    }
    // 1-based index, then an exact or partial title.
    if (want.size() <= 4 &&
        std::all_of(want.begin(), want.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; })) {
        const size_t index = static_cast<size_t>(_wtoi(want.c_str()));
        if (index >= 1 && index <= s.window_tabs.items.size()) {
            SwitchTab(s, index - 1);
            return true;
        }
    }
    const std::wstring needle = Lower(want);
    for (size_t i = 0; i < s.window_tabs.items.size(); ++i) {
        const LayoutTab* tab = s.window_tabs.items[i].get();
        const app::Pane* pane = tab && !tab->panes.empty() ? tab->panes[0].get() : nullptr;
        const app::Tab* view = pane ? pane->ActiveTab() : nullptr;
        if (!view) continue;
        const std::wstring title = Lower(app::TabTitle(view->current_path));
        if (title.find(needle) != std::wstring::npos) {
            SwitchTab(s, i);
            return true;
        }
    }
    error = L"no tab has that title";
    return false;
}

bool RunSelectItems(AppState& s, const json::Value& act, std::wstring& error) {
    app::Pane* pane = FocusPaneArg(s, act);
    app::Tab* tab = pane ? pane->ActiveTab() : nullptr;
    if (!tab || !tab->snapshot) {
        error = L"no folder listing to select in";
        return false;
    }
    static const std::vector<std::wstring> kDoc{L".txt", L".md", L".pdf", L".doc", L".docx",
                                                L".xls", L".xlsx", L".ppt", L".pptx", L".rtf", L".csv"};
    static const std::vector<std::wstring> kImage{L".jpg", L".jpeg", L".png", L".gif", L".bmp",
                                                  L".webp", L".heic", L".tif", L".tiff", L".svg", L".ico"};
    static const std::vector<std::wstring> kVideo{L".mp4", L".mkv", L".avi", L".mov", L".wmv",
                                                  L".flv", L".webm", L".m4v", L".ts"};
    static const std::vector<std::wstring> kAudio{L".mp3", L".wav", L".flac", L".aac", L".ogg",
                                                  L".m4a", L".wma"};
    static const std::vector<std::wstring> kArchive{L".zip", L".rar", L".7z", L".tar", L".gz",
                                                    L".bz2", L".xz", L".iso"};
    static const std::vector<std::wstring> kCode{L".c", L".cpp", L".h", L".hpp", L".py", L".js",
                                                 L".ts", L".java", L".cs", L".go", L".rs", L".html",
                                                 L".css", L".json", L".xml", L".yml", L".yaml",
                                                 L".sh", L".ps1", L".bat", L".sql"};

    const std::wstring name = Lower(json::Wide(act.get_string("name")));
    const std::string type = act.get_string("type");
    const std::wstring tag_ref = json::Wide(act.get_string("tag"));
    app::TagId tag_id;
    if (!tag_ref.empty()) {
        tag_id = s.places.ResolveTagRef(tag_ref);
        if (tag_id.empty()) {
            error = L"no such tag";
            return false;
        }
    }
    const json::Value* selected_arg = act.find("selected");
    bool filter_selected = false;
    bool want_selected = false;
    if (selected_arg) {
        if (!selected_arg->is_bool()) {
            error = L"selected must be true or false";
            return false;
        }
        filter_selected = true;
        want_selected = selected_arg->as_bool();
    }
    std::vector<std::wstring> exts;
    if (const json::Value* list = act.find("extensions"); list && list->is_array()) {
        for (const json::Value& raw : list->items()) {
            std::wstring ext = Lower(json::Wide(raw.as_string()));
            if (ext.empty()) continue;
            if (ext[0] != L'.') ext.insert(ext.begin(), L'.');
            exts.push_back(std::move(ext));
        }
    }
    std::vector<std::wstring> wanted_paths;
    if (const json::Value* list = act.find("items"); list && list->is_array()) {
        for (const json::Value& raw : list->items())
            wanted_paths.push_back(Lower(json::Wide(raw.as_string())));
    }
    const json::Value* modified = act.find("modified");
    const json::Value* size = act.find("size");

    auto matches_type = [&](const fs::DirEntry& e) {
        if (type.empty()) return true;
        if (type == "folder") return e.is_dir;
        if (e.is_dir) return false;
        const size_t dot = e.name.find_last_of(L'.');
        if (dot == std::wstring::npos) return false;
        const std::wstring ext = Lower(e.name.substr(dot));
        auto in = [&](const std::vector<std::wstring>& set) {
            return std::find(set.begin(), set.end(), ext) != set.end();
        };
        if (type == "document") return in(kDoc);
        if (type == "image") return in(kImage);
        if (type == "video") return in(kVideo);
        if (type == "audio") return in(kAudio);
        if (type == "archive") return in(kArchive);
        if (type == "code") return in(kCode);
        return true;
    };

    // modified: today|yesterday|this_week|last_7_days|this_month|last_month,
    // or {after, before} as YYYY-MM-DD (local dates).
    auto matches_modified = [&](const fs::DirEntry& e) {
        if (!modified) return true;
        FILETIME local{};
        SYSTEMTIME civil{};
        if (!FileTimeToLocalFileTime(&e.mtime, &local) ||
            !FileTimeToSystemTime(&local, &civil))
            return false;
        auto days_from_civil = [](int y, int m, int d) {
            y -= m <= 2;
            const long long era = (y >= 0 ? y : y - 399) / 400;
            const unsigned yoe = static_cast<unsigned>(y - era * 400);
            const unsigned doy = static_cast<unsigned>((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
            const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
            return era * 146097ll + static_cast<long long>(doe) - 719468ll;
        };
        SYSTEMTIME now{};
        GetLocalTime(&now);
        const long long today = days_from_civil(now.wYear, now.wMonth, now.wDay);
        const long long day = days_from_civil(civil.wYear, civil.wMonth, civil.wDay);
        if (modified->is_string()) {
            const std::string what = modified->as_string();
            if (what == "today") return day == today;
            if (what == "yesterday") return day == today - 1;
            if (what == "this_week") {
                const long long since = today - ((now.wDayOfWeek + 6) % 7);  // Monday first
                return day >= since && day <= today;
            }
            if (what == "last_7_days") return day >= today - 7 && day <= today;
            if (what == "this_month") return civil.wYear == now.wYear && civil.wMonth == now.wMonth;
            if (what == "last_month") {
                int y = now.wYear;
                int m = static_cast<int>(now.wMonth) - 1;
                if (m < 1) {
                    m = 12;
                    --y;
                }
                return civil.wYear == y && civil.wMonth == m;
            }
            return true;
        }
        if (modified->is_object()) {
            auto bound = [&](const std::string& text, long long& out) {
                int y = 0, m = 0, d = 0;
                if (sscanf_s(text.c_str(), "%d-%d-%d", &y, &m, &d) != 3) return false;
                if (m < 1 || m > 12 || d < 1 || d > 31) return false;
                out = days_from_civil(y, m, d);
                return true;
            };
            const std::string after = modified->get_string("after");
            const std::string before = modified->get_string("before");
            long long a = 0, b = 0;
            if (!after.empty()) {
                if (!bound(after, a)) return false;
                if (day < a) return false;
            }
            if (!before.empty()) {
                if (!bound(before, b)) return false;
                if (day > b) return false;
            }
        }
        return true;
    };
    auto matches_size = [&](const fs::DirEntry& e) {
        if (!size || !size->is_object()) return true;
        const uint64_t larger = static_cast<uint64_t>((std::max)(0.0, size->find("larger_than")
                                                                          ? size->find("larger_than")->as_number()
                                                                          : 0.0));
        const uint64_t smaller = static_cast<uint64_t>((std::max)(0.0, size->find("smaller_than")
                                                                           ? size->find("smaller_than")->as_number()
                                                                           : 0.0));
        if (larger && e.size <= larger) return false;
        if (smaller && e.size >= smaller) return false;
        return true;
    };

    std::vector<int> matched;
    for (size_t i = 0; i < tab->snapshot->size(); ++i) {
        const fs::DirEntry& e = (*tab->snapshot)[i];
        if (!name.empty() && Lower(e.name).find(name) == std::wstring::npos) continue;
        if (!tag_id.empty()) {
            const std::wstring full =
                e.full_path.empty() ? JoinLeaf(tab->current_path, e.name) : e.full_path;
            if (!s.places.PathHasTag(full, s.places.FindTagIndex(tag_id))) continue;
        }
        if (filter_selected) {
            const int index = static_cast<int>(i);
            const bool is_selected =
                tab->all_selected || tab->IsSelected(index) || tab->selected_index == index;
            if (is_selected != want_selected) continue;
        }
        if (!matches_type(e)) continue;
        if (!exts.empty() && e.is_dir) continue;
        if (!exts.empty()) {
            const size_t dot = e.name.find_last_of(L'.');
            if (dot == std::wstring::npos) continue;
            const std::wstring ext = Lower(e.name.substr(dot));
            if (std::find(exts.begin(), exts.end(), ext) == exts.end()) continue;
        }
        if (!wanted_paths.empty()) {
            const std::wstring full =
                Lower(e.full_path.empty() ? JoinLeaf(tab->current_path, e.name) : e.full_path);
            if (std::find(wanted_paths.begin(), wanted_paths.end(), full) == wanted_paths.end()) continue;
        }
        if (!matches_modified(e)) continue;
        if (!matches_size(e)) continue;
        matched.push_back(static_cast<int>(i));
    }

    std::vector<int> selection;
    const std::string mode = act.get_string("mode", "replace");
    if (mode != "replace") {
        if (tab->all_selected) {
            for (size_t i = 0; i < tab->snapshot->size(); ++i) selection.push_back(static_cast<int>(i));
        } else {
            selection.assign(tab->selected.begin(), tab->selected.end());
            if (selection.empty() && tab->selected_index >= 0) selection.push_back(tab->selected_index);
        }
    }
    if (mode == "add") {
        for (int index : matched)
            if (std::find(selection.begin(), selection.end(), index) == selection.end())
                selection.push_back(index);
    } else if (mode == "remove") {
        std::erase_if(selection, [&](int index) {
            return std::find(matched.begin(), matched.end(), index) != matched.end();
        });
    } else {
        selection = std::move(matched);
    }
    tab->SelectIndices(selection);
    InvalidateRect(s.hwnd, nullptr, FALSE);
    return true;
}

bool RunFileNewFolder(AppState& s, const json::Value& act, std::wstring& error) {
    app::Tab* tab = ActiveTab(s);
    if (!tab || tab->current_path.empty() || tab->net_readonly || fs::IsVirtualPath(tab->current_path)) {
        error = L"the open folder cannot take a new folder";
        return false;
    }
    std::wstring name = json::Wide(act.get_string("name"));
    if (name.empty()) name = l10n::Get(l10n::StringId::NewFolder);
    std::erase_if(name, [](wchar_t c) {
        return c == L'<' || c == L'>' || c == L':' || c == L'"' || c == L'/' || c == L'\\' ||
               c == L'|' || c == L'?' || c == L'*';
    });
    while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) name.pop_back();
    if (name.empty()) {
        error = L"the name has no usable characters";
        return false;
    }
    const std::wstring unique = UniqueChildName(tab->current_path, name, L"");
    ops::OpRequest req;
    req.type = ops::OpType::CreateFolder;
    req.sources.push_back(JoinLeaf(tab->current_path, unique));
    s.ops.Submit(std::move(req));
    InvalidateRect(s.hwnd, nullptr, FALSE);
    return true;
}

int SelectedFolders(AppState& s);

bool RunStep(AppState& s, const ActionRow& row, const json::Value& act, std::wstring& error,
             json::Value* data = nullptr) {
    switch (row.kind) {
    case Kind::Command:
        if (row.menu == CmdCompareSideBySide && SelectedFolders(s) != 2) {
            error = L"select two folders in one folder first";
            return false;
        }
        if (row.shortcut != ShortcutCommand::None) {
            if (!RunShortcutCommand(s, static_cast<int>(row.shortcut))) {
                error = L"nothing to do right now (maybe nothing is selected)";
                return false;
            }
            return true;
        }
        DispatchMenuCommand(s, row.menu);
        return true;
    case Kind::Layout: return RunLayout(s, act, error);
    case Kind::NavGo: return RunNavGo(s, act, error);
    case Kind::WindowNew: {
        WindowInit init;
        const std::string raw = act.get_string("path");
        if (!raw.empty()) {
            bool ok = false;
            init.path = ResolvedPath(raw, ok);
            if (!ok) {
                error = L"not a folder path";
                return false;
            }
        }
        OpenLulingWindow(s, init);
        return true;
    }
    case Kind::WindowMerge:
        if (MergeWindowsInto(s) == 0) {
            error = L"there is only one window";
            return false;
        }
        return true;
    case Kind::WindowOverview: ToggleWindowOverview(s); return true;
    case Kind::ThisPc: OpenTabAt(s, L""); return true;
    case Kind::TabNew: return RunTabNew(s, act, error);
    case Kind::TabActivate: return RunTabActivate(s, act, error);
    case Kind::TabToWindow: {
        const size_t tab = s.window_tabs.active;
        if (tab >= s.window_tabs.items.size()) return false;
        WindowInit init;
        init.adopt_from = &s;
        init.adopt_index = tab;
        OpenLulingWindow(s, init);
        return true;
    }
    case Kind::PaneToWindow: {
        int64_t pane = 0;
        const json::Value* v = act.find("pane");
        if (!v || !v->get_int(pane, 1, 8)) pane = 1;
        if (!DetachPaneToWindow(s, static_cast<int>(pane) - 1)) {
            error = L"the active layout has no such second pane";
            return false;
        }
        return true;
    }
    case Kind::ViewMode: return RunViewMode(s, act, error);
    case Kind::ViewSort: return RunViewSort(s, act, error);
    case Kind::ViewGroup: return RunViewGroup(s, act, error);
    case Kind::ViewFolders: {
        const std::string order = act.get_string("order");
        if (order == "top") DispatchMenuCommand(s, CmdFolderSortTop);
        else if (order == "follow") DispatchMenuCommand(s, CmdFolderSortFollow);
        else if (order == "mixed") DispatchMenuCommand(s, CmdFolderSortMixed);
        else {
            error = L"unknown order (top, follow, mixed)";
            return false;
        }
        return true;
    }
    case Kind::SidebarToggle: {
        const bool show = act.get_bool("show", s.appPrefs.sidebar_collapsed);
        if (show == s.appPrefs.sidebar_collapsed) ToggleSidebarCollapsed(s);
        return true;
    }
    case Kind::FavbarToggle: {
        const bool show = act.get_bool("show", !s.appPrefs.favorites_bar);
        if (show != s.appPrefs.favorites_bar) ToggleFavoritesBar(s);
        return true;
    }
    case Kind::DetailsToggle: {
        const bool show = act.get_bool("show", !s.showDetailsPanel);
        if (show != s.showDetailsPanel) DispatchMenuCommand(s, CmdDetailsPanel);
        return true;
    }
    case Kind::SelectAll: DispatchMenuCommand(s, CmdSelectAll); return true;
    case Kind::SelectClear:
        if (app::Tab* tab = ActiveTab(s)) tab->ClearSelection();
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return true;
    case Kind::SelectItems: return RunSelectItems(s, act, error);
    case Kind::FileNewFolder: return RunFileNewFolder(s, act, error);
    case Kind::FindDuplicates: {
        json::Value args = act;
        if (!args.find("folders")) {
            const std::wstring folder = CurrentFolderPath(s);
            if (folder.empty()) {
                error = L"no folder to search";
                return false;
            }
            json::Value folders = json::Value::Array();
            folders.push(json::Utf8(folder));
            args.set("folders", std::move(folders));
        }
        std::atomic<bool> cancelled{false};
        app::ai::ToolOutcome out = app::ai::RunExtraTool("find_duplicates", args, cancelled);
        if (!out.ok) {
            error = json::Wide(out.message);
            return false;
        }
        if (data) *data = std::move(out.data);
        return true;
    }
    case Kind::FileOrganize: {
        json::Value args = act;
        if (!args.find("folder")) {
            const std::wstring folder = CurrentFolderPath(s);
            if (folder.empty()) {
                error = L"no folder to organize";
                return false;
            }
            args.set("folder", json::Utf8(folder));
        }
        // Pulse's {moves:[{item,dest}]} becomes Luling's {groups:[{name,items}]}.
        if (const json::Value* moves = args.find("moves"); moves && moves->is_array()) {
            std::map<std::wstring, std::vector<std::wstring>> by_dest;
            for (const json::Value& move : moves->items()) {
                const std::wstring item = json::Wide(move.get_string("item"));
                const std::wstring dest = json::Wide(move.get_string("dest"));
                if (item.empty() || dest.empty()) {
                    error = L"every move needs item and dest";
                    return false;
                }
                by_dest[dest].push_back(item);
            }
            json::Value groups = json::Value::Array();
            for (const auto& [dest, items] : by_dest) {
                json::Value group = json::Value::Object();
                group.set("name", json::Utf8(dest));
                json::Value list = json::Value::Array();
                for (const std::wstring& item : items) list.push(json::Utf8(item));
                group.set("items", std::move(list));
                groups.push(std::move(group));
            }
            args.set("groups", std::move(groups));
        }
        app::ai::OrganizePlan plan;
        std::string code, message;
        if (!app::ai::ParseOrganizePlan(args, plan, code, message)) {
            error = json::Wide(message);
            return false;
        }
        FILETIME now{};
        GetSystemTimeAsFileTime(&now);
        const uint64_t group =
            (static_cast<uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
        const std::wstring label = l10n::Pick(L"鹿铃助手整理", L"Luling assistant organize");
        size_t queued = 0;
        for (const app::ai::OrganizeGroup& g : plan.groups) {
            if (g.exists) continue;
            ops::OpRequest req;
            req.type = ops::OpType::CreateFolder;
            req.sources.push_back(JoinLeaf(plan.folder, g.name));
            req.undo_group = group;
            req.undo_label = label;
            s.ops.Submit(std::move(req));
            ++queued;
        }
        for (const app::ai::OrganizeGroup& g : plan.groups) {
            if (g.items.empty()) continue;
            ops::OpRequest req;
            req.type = ops::OpType::Move;
            for (const std::wstring& name : g.items)
                req.sources.push_back(JoinLeaf(plan.folder, name));
            req.dest_dir = JoinLeaf(plan.folder, g.name);
            req.collision_policy = ops::CollisionPolicy::KeepBoth;
            req.undo_group = group;
            req.undo_label = label;
            s.ops.Submit(std::move(req));
            ++queued;
        }
        if (data) {
            data->set("ok", true);
            data->set("folder", json::Utf8(plan.folder));
            data->set("groups", static_cast<int64_t>(plan.groups.size()));
            data->set("moved", static_cast<int64_t>(plan.total));
            data->set("queued", static_cast<int64_t>(queued));
        }
        return true;
    }
    case Kind::CloudKeep:
    case Kind::CloudFree: {
        std::vector<std::wstring> paths;
        if (const json::Value* list = act.find("paths"); list && list->is_array()) {
            for (const json::Value& raw : list->items())
                paths.push_back(json::Wide(raw.as_string()));
        }
        if (paths.empty()) paths = SelectedPaths(s);
        if (paths.empty()) {
            const std::wstring folder = CurrentFolderPath(s);
            if (!folder.empty()) paths.push_back(folder);
        }
        if (paths.empty()) {
            error = L"select at least one item first";
            return false;
        }
        const bool keep = row.kind == Kind::CloudKeep;
        size_t changed = 0;
        for (const std::wstring& path : paths) {
            const DWORD attrs = GetFileAttributesW(path.c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES) continue;
            DWORD next = attrs;
            if (keep) {
                next |= FILE_ATTRIBUTE_PINNED;
                next &= ~FILE_ATTRIBUTE_UNPINNED;
            } else {
                next |= FILE_ATTRIBUTE_UNPINNED;
                next &= ~FILE_ATTRIBUTE_PINNED;
            }
            if (next == attrs) continue;
            if (SetFileAttributesW(path.c_str(), next)) {
                SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, path.c_str(), nullptr);
                ++changed;
            }
        }
        if (!changed) {
            error = L"the items are not cloud placeholders (or already match)";
            return false;
        }
        if (data) data->set("changed", static_cast<int64_t>(changed));
        return true;
    }
    case Kind::CloudDownload: {
        std::wstring path = json::Wide(act.get_string("path"));
        if (path.empty()) {
            const std::vector<std::wstring> selection = SelectedPaths(s);
            if (!selection.empty()) path = selection.front();
        }
        if (path.empty()) {
            error = L"no file to download";
            return false;
        }
        std::thread([path] {
            HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) return;
            char buffer[64 * 1024];
            DWORD read = 0;
            ReadFile(file, buffer, sizeof(buffer), &read, nullptr);
            CloseHandle(file);
        }).detach();
        if (data) data->set("started", true);
        return true;
    }
    case Kind::SmartViewSave: {
        app::Tab* tab = ActiveTab(s);
        if (!tab || tab->current_path.empty()) {
            error = L"no folder is open";
            return false;
        }
        const std::wstring root =
            path::StripExtendedPathPrefix(fs::NormalizePath(tab->current_path));
        std::wstring name = json::Wide(act.get_string("name"));
        if (name.empty()) {
            name = app::TabTitle(tab->current_path);
            if (!tab->filter_text.empty()) name += L" · " + tab->filter_text;
        }
        LayoutTab* layout = ActiveLayout(s);
        std::vector<std::wstring> panes;
        std::vector<ui::ViewMode> views;
        if (layout) {
            for (app::Pane* pane : layout->VisiblePanes()) {
                if (!pane) continue;
                app::Tab* pane_tab = pane->ActiveTab();
                if (!pane_tab) continue;
                panes.push_back(
                    path::StripExtendedPathPrefix(fs::NormalizePath(pane_tab->current_path)));
                views.push_back(pane_tab->view_mode);
            }
        }
        const int index = s.places.PinWorkspace(
            root, name, layout ? static_cast<int>(layout->layout) : 0, panes, views);
        if (index < 0 || static_cast<size_t>(index) >= s.places.workspaces.size()) {
            error = L"could not save the smart view";
            return false;
        }
        app::Workspace& workspace = s.places.workspaces[static_cast<size_t>(index)];
        workspace.smart_sort_column = static_cast<int>(tab->sort_column);
        workspace.smart_sort_direction =
            tab->sort_direction == ui::SortDirection::Desc ? 1 : 0;
        workspace.smart_group_by = tab->group_by;
        workspace.smart_view_mode = static_cast<int>(tab->view_mode);
        workspace.smart_wall = tab->wall;
        workspace.smart_filter = tab->filter_text;
        s.places.Save();
        if (data) {
            data->set("ok", true);
            data->set("name", json::Utf8(name));
            data->set("folder", json::Utf8(root));
        }
        return true;
    }
    case Kind::TagToggle: {
        const app::TagId id = ResolveTagArg(s, act);
        if (id.empty()) {
            error = L"no such tag";
            return false;
        }
        const std::vector<std::wstring> paths = SelectedPaths(s);
        if (paths.empty()) {
            error = L"select at least one item first";
            return false;
        }
        if (!ToggleTagForSelection(s, id, paths)) {
            error = L"could not change the tag";
            return false;
        }
        return true;
    }
    case Kind::TagClear: {
        const std::vector<std::wstring> paths = SelectedPaths(s);
        if (paths.empty()) {
            error = L"select at least one item first";
            return false;
        }
        std::vector<app::TagAdsUpdate> updates;
        for (const app::ColorTag& tag : s.places.tags)
            s.places.SetTagsBatch(tag.id, paths, false, &updates);
        if (!updates.empty()) QueueTagAds(s, std::move(updates));
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return true;
    }
    case Kind::TagCreate: {
        const std::wstring name = json::Wide(act.get_string("name"));
        if (name.empty()) {
            error = L"tag.create needs a name";
            return false;
        }
        uint32_t rgb = 0x3B82F6;
        if (!ParseRgbArg(act, rgb)) {
            error = L"color must be #RRGGBB";
            return false;
        }
        if (s.places.CreateTag(name, rgb).empty()) {
            error = L"a tag with that name already exists";
            return false;
        }
        return true;
    }
    case Kind::TagEdit: {
        const app::TagId id = ResolveTagArg(s, act);
        if (id.empty()) {
            error = L"no such tag";
            return false;
        }
        bool changed = false;
        const std::string name = act.get_string("name");
        if (!name.empty()) {
            if (!s.places.RenameTag(id, json::Wide(name))) {
                error = L"could not rename the tag (duplicate or empty name)";
                return false;
            }
            changed = true;
        }
        if (act.find("color")) {
            uint32_t rgb = 0;
            if (!ParseRgbArg(act, rgb) || !s.places.SetTagColor(id, rgb)) {
                error = L"color must be #RRGGBB";
                return false;
            }
            changed = true;
        }
        if (act.find("group")) {
            if (!s.places.SetTagGroup(id, json::Wide(act.get_string("group")))) {
                error = L"could not change the tag group";
                return false;
            }
            changed = true;
        }
        if (!changed) {
            error = L"tag.edit needs name, color or group";
            return false;
        }
        return true;
    }
    case Kind::TagDelete: {
        const app::TagId id = ResolveTagArg(s, act);
        if (id.empty()) {
            error = L"no such tag";
            return false;
        }
        if (!DeleteTagAndRefreshViews(s, id)) {
            error = L"could not delete the tag";
            return false;
        }
        return true;
    }
    case Kind::TagGroup: {
        const app::TagId id = ResolveTagArg(s, act);
        if (id.empty()) {
            error = L"no such tag";
            return false;
        }
        if (!s.places.SetTagGroup(id, json::Wide(act.get_string("group")))) {
            error = L"could not change the tag group";
            return false;
        }
        return true;
    }
    case Kind::FavAdd: {
        std::wstring path;
        const std::string raw = act.get_string("path");
        if (!raw.empty()) {
            bool ok = false;
            path = ResolvedPath(raw, ok);
            if (!ok) {
                error = L"not a folder path";
                return false;
            }
        } else {
            path = CurrentFolderPath(s);
        }
        if (path.empty()) {
            error = L"no folder";
            return false;
        }
        if (!s.places.IsStarred(path)) s.places.ToggleStarred(path);
        return true;
    }
    case Kind::QuickAccessPin: {
        std::wstring path;
        const std::string raw = act.get_string("path");
        if (!raw.empty()) {
            bool ok = false;
            path = ResolvedPath(raw, ok);
            if (!ok) {
                error = L"not a folder path";
                return false;
            }
        } else {
            path = CurrentFolderPath(s);
        }
        if (path.empty()) {
            error = L"no folder";
            return false;
        }
        if (!s.places.SetQuickAccessPinned({path}, act.get_bool("pinned", true))) {
            error = L"could not pin the folder";
            return false;
        }
        return true;
    }
    case Kind::RecentRemove: {
        std::wstring path;
        const std::string raw = act.get_string("path");
        if (!raw.empty()) {
            bool ok = false;
            path = ResolvedPath(raw, ok);
            if (!ok) {
                error = L"not a folder path";
                return false;
            }
        } else {
            path = CurrentFolderPath(s);
        }
        if (path.empty() || !s.places.RemoveRecent(path)) {
            error = L"the folder is not in the recent list";
            return false;
        }
        return true;
    }
    case Kind::TrayAdd:
        if (SelectedPaths(s).empty()) {
            error = L"select at least one item first";
            return false;
        }
        CollectToTray(s, false);
        return true;
    case Kind::TrayRemove: {
        const json::Value* batch = act.find("batch");
        if (!batch) {
            s.tray.Clear();
            InvalidateRect(s.hwnd, nullptr, FALSE);
            return true;
        }
        int64_t index = 0;
        if (!batch->get_int(index, 1, 9999)) {
            error = L"batch must be a 1-based batch number";
            return false;
        }
        ReleaseTrayBatch(s, static_cast<size_t>(index - 1));
        return true;
    }
    case Kind::TraySendTo: {
        bool ok = false;
        const std::wstring dir = ResolvedPath(act.get_string("dir"), ok);
        if (!ok) {
            error = L"not a folder path";
            return false;
        }
        SendTrayToDest(s, dir, act.get_bool("move", false));
        return true;
    }
    case Kind::TrayCompare: TrayToggleCompare(s); return true;
    case Kind::TrayTextDiff: TrayOpenTextDiff(s); return true;
    case Kind::TrayFindStale: TrayFindStale(s); return true;
    case Kind::WindowClose: PostMessageW(s.hwnd, WM_CLOSE, 0, 0); return true;
    case Kind::WindowMaximize:
        ShowWindow(s.hwnd, IsZoomed(s.hwnd) ? SW_RESTORE : SW_MAXIMIZE);
        return true;
    case Kind::WindowArrange: {
        const std::string arrangement = act.get_string("arrangement");
        WindowArrange kind;
        if (arrangement == "side_by_side") kind = WindowArrange::SideBySide;
        else if (arrangement == "stacked") kind = WindowArrange::Stacked;
        else if (arrangement == "columns") kind = WindowArrange::ThreeColumns;
        else if (arrangement == "tile") kind = WindowArrange::Tile;
        else if (arrangement == "primary_secondary") kind = WindowArrange::PrimarySecondary;
        else if (arrangement == "cascade") kind = WindowArrange::Cascade;
        else if (arrangement == "primary_right") kind = WindowArrange::PrimaryRight;
        else if (arrangement == "primary_top") kind = WindowArrange::PrimaryTop;
        else {
            error = L"unknown arrangement (side_by_side, stacked, columns, tile, "
                    L"primary_secondary, cascade, primary_right, primary_top)";
            return false;
        }
        ArrangeWindows(s, kind, act.get_bool("all_monitors", false));
        return true;
    }
    case Kind::WindowActivate: {
        int64_t index = 0;
        const json::Value* value = act.find("window");
        if (!value || !value->get_int(index, 1, 100)) {
            error = L"window.activate needs a 1-based window index";
            return false;
        }
        const std::vector<HWND> windows = LulingWindows();
        if (index < 1 || index > static_cast<int64_t>(windows.size())) {
            error = L"no such window";
            return false;
        }
        ShowWindow(windows[static_cast<size_t>(index - 1)], SW_RESTORE);
        SetForegroundWindow(windows[static_cast<size_t>(index - 1)]);
        return true;
    }
    case Kind::PaneFocus: {
        LayoutTab* layout = ActiveLayout(s);
        if (const json::Value* value = act.find("pane")) {
            int64_t index = 0;
            if (!value->get_int(index, 1, 8)) {
                error = L"pane must be a 1-based pane number";
                return false;
            }
            app::Pane* pane = PaneAt(s, static_cast<int>(index));
            if (!pane) {
                error = L"no such pane";
                return false;
            }
            FocusPane(s, pane);
            return true;
        }
        if (!layout || layout->panes.size() < 2) {
            error = L"there is only one pane";
            return false;
        }
        const size_t next = (static_cast<size_t>((std::max)(0, layout->focused_index)) + 1) %
                            layout->panes.size();
        if (!layout->panes[next]) {
            error = L"no such pane";
            return false;
        }
        FocusPane(s, layout->panes[next].get());
        return true;
    }
    case Kind::PaneMarkTarget: MarkTargetPane(s); return true;
    case Kind::PreviewStep: {
        const std::string direction = act.get_string("direction");
        const int step = direction == "prev" || direction == "previous" ? -1
                       : direction == "next" ? 1
                                             : 0;
        if (!step) {
            error = L"direction must be next or prev";
            return false;
        }
        NavigateQuickPreview(s, step);
        return true;
    }
    case Kind::SelectPattern: {
        app::Pane* pane = FocusPaneArg(s, act);
        app::Tab* tab = pane ? pane->ActiveTab() : nullptr;
        if (!tab || !tab->snapshot) {
            error = L"no folder listing to select in";
            return false;
        }
        const std::wstring pattern = Lower(json::Wide(act.get_string("pattern")));
        if (pattern.empty()) {
            error = L"select.pattern needs a pattern";
            return false;
        }
        std::vector<int> matched;
        for (size_t i = 0; i < tab->snapshot->size(); ++i) {
            if (WildcardMatch(Lower((*tab->snapshot)[i].name), pattern))
                matched.push_back(static_cast<int>(i));
        }
        std::vector<int> selection;
        const std::string mode = act.get_string("mode", "replace");
        if (mode != "replace") {
            if (tab->all_selected) {
                for (size_t i = 0; i < tab->snapshot->size(); ++i)
                    selection.push_back(static_cast<int>(i));
            } else {
                selection.assign(tab->selected.begin(), tab->selected.end());
                if (selection.empty() && tab->selected_index >= 0)
                    selection.push_back(tab->selected_index);
            }
        }
        if (mode == "add") {
            for (int index : matched)
                if (std::find(selection.begin(), selection.end(), index) == selection.end())
                    selection.push_back(index);
        } else if (mode == "remove") {
            std::erase_if(selection, [&](int index) {
                return std::find(matched.begin(), matched.end(), index) != matched.end();
            });
        } else if (mode == "replace") {
            selection = std::move(matched);
        } else {
            error = L"mode must be replace, add or remove";
            return false;
        }
        tab->SelectIndices(selection);
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return true;
    }
    case Kind::KeymapRead: {
        const std::wstring want = Lower(json::Wide(act.get_string("command")));
        if (!data) return true;
        json::Value bindings = json::Value::Array();
        for (const ShortcutNameRow& name : kShortcutNames) {
            if (!want.empty() && want != name.name) continue;
            json::Value binding = json::Value::Object();
            binding.set("command", json::Utf8(name.name));
            json::Value keys = json::Value::Array();
            for (const ShortcutChord& chord :
                 EffectiveShortcuts(s.appPrefs.shortcut_bindings, name.command))
                keys.push(json::Utf8(DescribeShortcut(chord)));
            binding.set("keys", std::move(keys));
            bindings.push(std::move(binding));
        }
        if (!want.empty() && bindings.size() == 0) {
            error = L"unknown shortcut command";
            return false;
        }
        data->set("bindings", std::move(bindings));
        return true;
    }
    case Kind::KeymapSet: {
        const ShortcutCommand command = ShortcutFromName(json::Wide(act.get_string("command")));
        if (command == ShortcutCommand::None) {
            error = L"unknown shortcut command";
            return false;
        }
        ShortcutChord chord;
        if (!ParseChordText(json::Wide(act.get_string("key")), chord)) {
            error = L"key must be like Ctrl+Shift+K";
            return false;
        }
        if (ShortcutOwner(s.appPrefs.shortcut_bindings, chord.vk, chord.mods, command) !=
            ShortcutCommand::None) {
            error = L"that key is already used by another command";
            return false;
        }
        SetShortcut(s.appPrefs.shortcut_bindings, command, chord.vk, chord.mods);
        s.appPrefs.Save();
        return true;
    }
    case Kind::ShellVerbs: {
        std::wstring ext = json::Wide(act.get_string("ext"));
        if (ext.empty()) {
            std::wstring path = json::Wide(act.get_string("path"));
            if (path.empty()) path = CurrentFolderPath(s);
            if (path.empty()) {
                error = L"no file or folder";
                return false;
            }
            const DWORD attrs = GetFileAttributesW(path.c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
                ext = L":folder";
            } else {
                const size_t dot = path.find_last_of(L'.');
                if (dot != std::wstring::npos && dot + 1 < path.size())
                    ext = Lower(path.substr(dot));
            }
        }
        if (ext.empty()) {
            error = L"shell.verbs needs a file extension or a folder";
            return false;
        }
        const std::vector<StaticVerb> verbs = EnumerateStaticVerbs(ext);
        if (!data) return true;
        json::Value list = json::Value::Array();
        for (const StaticVerb& verb : verbs) {
            json::Value verb_row = json::Value::Object();
            verb_row.set("verb", json::Utf8(verb.verb));
            verb_row.set("title", json::Utf8(verb.display));
            if (!verb.app_path.empty()) verb_row.set("app", json::Utf8(verb.app_path));
            list.push(std::move(verb_row));
        }
        data->set("verbs", std::move(list));
        return true;
    }
    case Kind::ShellRunVerb: {
        std::wstring path = json::Wide(act.get_string("path"));
        if (path.empty()) {
            const std::vector<std::wstring> selection = SelectedPaths(s);
            if (!selection.empty()) path = selection.front();
        }
        if (path.empty()) path = CurrentFolderPath(s);
        const std::wstring verb = json::Wide(act.get_string("verb"));
        if (path.empty() || verb.empty()) {
            error = L"shell.run_verb needs a path and a verb";
            return false;
        }
        s.ops.ExecuteVerb(path, verb);
        return true;
    }
    case Kind::SettingsRead: {
        if (!data) return true;
        data->set("theme", s.appPrefs.theme_mode == 1 ? "light"
                        : s.appPrefs.theme_mode == 2 ? "dark"
                                                     : "system");
        data->set("row_height", s.appPrefs.row_height <= 28 ? "compact"
                              : s.appPrefs.row_height >= 40 ? "roomy"
                                                            : "standard");
        data->set("language", json::Utf8(s.appPrefs.language));
        data->set("show_hidden", s.appPrefs.show_hidden_files);
        data->set("show_protected", s.appPrefs.show_protected_os_files);
        data->set("show_performance", s.appPrefs.show_status_performance);
        data->set("list_smart_date", s.appPrefs.list_smart_date);
        data->set("list_zebra_rows", s.appPrefs.list_zebra_rows);
        data->set("list_size_bar", s.appPrefs.list_size_bar);
        return true;
    }
    case Kind::SettingsSet: {
        const std::wstring key = json::Wide(act.get_string("key"));
        const std::wstring value = json::Wide(act.get_string("value"));
        auto true_value = [&] {
            return value == L"true" || value == L"1" || value == L"on" || value == L"yes";
        };
        bool applied = false;
        if (key == L"theme") {
            SetThemeMode(s, value == L"light" ? 1 : value == L"dark" ? 2 : 0);
            applied = true;
        } else if (key == L"row_height") {
            s.settings.RowHeight(value == L"compact" ? 0 : value == L"roomy" ? 2 : 1);
            applied = true;
        } else if (key == L"language") {
            s.settings.Language(value);
            applied = true;
        } else {
            int toggle = -1;
            bool current = false;
            if (key == L"show_hidden") { toggle = 5; current = s.appPrefs.show_hidden_files; }
            else if (key == L"show_protected") { toggle = 16; current = s.appPrefs.show_protected_os_files; }
            else if (key == L"show_performance") { toggle = 4; current = s.appPrefs.show_status_performance; }
            else if (key == L"list_smart_date") { toggle = 17; current = s.appPrefs.list_smart_date; }
            else if (key == L"list_zebra_rows") { toggle = 18; current = s.appPrefs.list_zebra_rows; }
            else if (key == L"list_size_bar") { toggle = 19; current = s.appPrefs.list_size_bar; }
            if (toggle >= 0 && true_value() != current) s.settings.ToggleUi(toggle);
            applied = toggle >= 0;
        }
        if (!applied) {
            error = L"unknown setting (theme, row_height, language, show_hidden, show_protected, "
                    L"show_performance, list_smart_date, list_zebra_rows, list_size_bar)";
            return false;
        }
        if (data) {
            data->set("key", json::Utf8(key));
            data->set("value", json::Utf8(value));
        }
        return true;
    }
    case Kind::IndexStatus: {
        if (!data) return true;
        data->set("service_installed", s.index.ServiceInstalled());
        data->set("connected", s.index.Connected());
        data->set("service_mode", s.index.ServiceMode());
        data->set("status", json::Utf8(s.index.Status()));
        json::Value volumes = json::Value::Array();
        for (const index::VolumeInfo& volume : s.index.Volumes()) {
            json::Value volume_row = json::Value::Object();
            volume_row.set("id", json::Utf8(volume.id));
            volume_row.set("label", json::Utf8(volume.label));
            volume_row.set("mount", json::Utf8(volume.mount_point));
            volume_row.set("enabled", volume.enabled);
            volume_row.set("online", volume.online);
            volume_row.set("indexed_items", static_cast<int64_t>(volume.indexed_items));
            volume_row.set("progress", static_cast<int64_t>(volume.progress));
            volume_row.set("state", json::Utf8(volume.state));
            if (!volume.error.empty()) volume_row.set("error", json::Utf8(volume.error));
            volumes.push(std::move(volume_row));
        }
        data->set("volumes", std::move(volumes));
        return true;
    }
    }
    error = L"unknown action";
    return false;
}

int SelectionCount(AppState& s) {
    const app::Tab* tab = ActiveTab(s);
    if (!tab) return 0;
    if (tab->all_selected) return static_cast<int>(tab->EntryCount());
    return static_cast<int>(tab->selected.size());
}

int SelectedFolders(AppState& s) {
    const app::Tab* tab = ActiveTab(s);
    if (!tab || !tab->snapshot) return 0;
    int folders = 0;
    if (tab->all_selected) {
        for (const auto& e : *tab->snapshot) folders += e.is_dir ? 1 : 0;
    } else {
        for (int index : tab->selected)
            if (index >= 0 && index < static_cast<int>(tab->snapshot->size()) &&
                (*tab->snapshot)[static_cast<size_t>(index)].is_dir)
                ++folders;
    }
    return folders;
}

// The row's current value and whether it can run now, for find_actions.
void RowStatus(AppState& s, const ActionRow& row, json::Value& out) {
    app::Tab* tab = ActiveTab(s);
    LayoutTab* layout = ActiveLayout(s);
    switch (row.kind) {
    case Kind::ViewMode:
        if (tab) out.set("value", ViewName(tab->view_mode));
        break;
    case Kind::ViewSort:
        if (tab) {
            std::string text = SortName(tab->sort_column);
            text += tab->sort_direction == ui::SortDirection::Desc ? " desc" : " asc";
            out.set("value", text);
        }
        break;
    case Kind::ViewGroup:
        if (tab) out.set("value", GroupName(tab->group_by));
        break;
    case Kind::Layout:
        if (layout) out.set("value", LayoutName(layout->layout));
        break;
    case Kind::SidebarToggle: out.set("value", s.appPrefs.sidebar_collapsed ? "collapsed" : "shown"); break;
    case Kind::FavbarToggle: out.set("value", s.appPrefs.favorites_bar ? "shown" : "hidden"); break;
    case Kind::DetailsToggle: out.set("value", s.showDetailsPanel ? "shown" : "hidden"); break;
    default: break;
    }
    const int selected = SelectionCount(s);
    if (row.shortcut == ShortcutCommand::Rename || row.shortcut == ShortcutCommand::QuickPreview ||
        row.shortcut == ShortcutCommand::Properties || row.shortcut == ShortcutCommand::Copy) {
        if (selected == 0) {
            out.set("enabled", false);
            out.set("why", l10n::Pick(L"先选中一个项目", L"Select an item first"));
        }
    }
    if (row.menu == CmdCompareSideBySide && SelectedFolders(s) != 2) {
        out.set("enabled", false);
        out.set("why", l10n::Pick(L"先在同一个文件夹里选中两个文件夹",
                                  L"Select two folders in one folder first"));
    }
}

}  // namespace

bool IsActionTool(const std::string& name) {
    return name == "find_actions" || name == "run_actions";
}

ToolOutcome RunFindActions(AppState& s, const json::Value& args) {
    const std::wstring raw_query = json::Wide(args.get_string("query"));
    const std::wstring query = Lower(raw_query);
    int64_t limit = 8;
    if (const json::Value* v = args.find("limit"); v) {
        int64_t n = 0;
        if (v->get_int(n, 1, 40)) limit = n;
    }
    struct Hit {
        const ActionRow* row;
        int score;
        size_t order;
    };
    std::vector<Hit> hits;
    for (size_t i = 0; i < std::size(kActions); ++i) {
        const ActionRow& row = kActions[i];
        const std::wstring title = Lower(RowTitle(row));
        const std::wstring id = Lower(json::Wide(row.id));
        const std::wstring cat = Lower(CategoryTitle(row));
        const std::wstring keys = Lower(row.keywords);
        int score = 0;
        if (query.empty()) {
            score = 1;
        } else if (title == query || id == query) {
            score = 6;
        } else if (title.starts_with(query) || id.starts_with(query)) {
            score = 5;
        } else if (id.find(query) != std::wstring::npos) {
            score = 4;
        } else if (title.find(query) != std::wstring::npos) {
            score = 3;
        } else if (keys.find(query) != std::wstring::npos) {
            score = 2;
        } else if (cat.find(query) != std::wstring::npos) {
            score = 1;
        } else if (index::FindPinyinMatch(RowTitle(row), query) ||
                   index::FindPinyinMatch(row.keywords, query)) {
            score = 1;
        }
        if (score > 0) hits.push_back({&row, score, i});
    }
    std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.order < b.order;
    });
    json::Value actions = json::Value::Array();
    for (size_t i = 0; i < hits.size() && static_cast<int64_t>(i) < limit; ++i) {
        const ActionRow& row = *hits[i].row;
        json::Value item = json::Value::Object();
        item.set("id", row.id);
        item.set("title", json::Utf8(RowTitle(row)));
        item.set("category", json::Utf8(CategoryTitle(row)));
        item.set("risk", row.risk);
        if (row.args && row.args[0]) item.set("args", json::Utf8(row.args));
        const std::wstring key = ShortcutText(s, row.shortcut);
        if (!key.empty()) item.set("shortcut", json::Utf8(key));
        RowStatus(s, row, item);
        if (!item.find("enabled")) item.set("enabled", true);
        actions.push(std::move(item));
    }
    ToolOutcome out;
    out.data = json::Value::Object();
    out.data.set("actions", std::move(actions));
    out.data.set("matched", static_cast<int64_t>(hits.size()));
    if (hits.empty())
        out.data.set("note", "nothing matched; try other words (Chinese or English)");
    out.ok = true;
    return out;
}

ToolOutcome RunRunActions(AppState& s, const json::Value& args) {
    ToolOutcome out;
    const json::Value* list = args.find("steps");
    if (!list || !list->is_array() || list->size() == 0) {
        out.code = "no_steps";
        out.message = "No steps were given.";
        return out;
    }
    if (list->size() > 12) {
        out.code = "too_many";
        out.message = "At most 12 steps per call.";
        return out;
    }
    json::Value results = json::Value::Array();
    bool all_ok = true;
    size_t stopped = 0;
    std::wstring failure;
    for (const json::Value& entry : list->items()) {
        const std::string id = entry.is_object() ? entry.get_string("action") : entry.as_string();
        json::Value act = json::Value::Object();
        if (const json::Value* step_args = entry.find("args");
            step_args && step_args->is_object())
            act = *step_args;
        json::Value item = json::Value::Object();
        item.set("action", id);
        const ActionRow* row = FindRow(id);
        if (!row) {
            item.set("ok", false);
            item.set("error", "unknown action (find_actions lists them)");
            results.push(std::move(item));
            all_ok = false;
            failure = L"unknown action " + json::Wide(id);
            stopped = results.size();
            break;
        }
        std::wstring error;
        json::Value step_data = json::Value::Object();
        const bool ran = RunStep(s, *row, act, error, &step_data);
        item.set("ok", ran);
        if (!ran) {
            item.set("error", json::Utf8(error.empty() ? std::wstring(L"failed") : error));
            results.push(std::move(item));
            all_ok = false;
            failure = L"step " + std::to_wstring(results.size()) + L" (" + json::Wide(id) + L"): " +
                      (error.empty() ? std::wstring(L"failed") : error);
            stopped = results.size();
            break;
        }
        if (step_data.size() > 0) item.set("data", std::move(step_data));
        results.push(std::move(item));
    }
    out.data = json::Value::Object();
    out.data.set("results", std::move(results));
    if (stopped && stopped < list->size()) out.data.set("stopped", static_cast<int64_t>(stopped));
    out.ok = all_ok;
    if (!all_ok) {
        out.code = "step_failed";
        out.message = json::Utf8(failure);
    } else {
        InvalidateRect(s.hwnd, nullptr, FALSE);
    }
    return out;
}

}  // namespace luling::app::ai
