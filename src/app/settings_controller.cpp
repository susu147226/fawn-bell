#include "../common/windows_compat.h"
#include "../common/localization.h"
#include "../common/hsl_color.h"
#include "../fs/fs_enum.h"
#include "settings_controller.h"
#include "system_ctx_model.h"
#include "blank_pane_click.h"
#include "default_file_manager.h"
#include "dialog_auto_apply.h"
#include "../dialog_bridge/registration.h"
#include "shell_integration_registry.h"
#include "../index/index_client.h"
#include "../index/index_config.h"
#include "../index/network_agent_client.h"
#include "../common/preview_packs.h"
#include "../common/runtime_log.h"
#include "../common/debug_log.h"
#include "pack_catalog.h"
#include "../ui/quick_preview_command.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cwchar>
#include <thread>

namespace luling::app {

namespace {

template <size_t Size>
bool SelectValue(int index, const int (&values)[Size], int& target) {
    if (index < 0 || index >= static_cast<int>(Size) || target == values[index]) return false;
    target = values[index];
    return true;
}

std::wstring ModuleExePath() {
    wchar_t path[32768]{};
    const DWORD size = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    return std::wstring(path, size);
}

std::wstring DialogPolicyError(const std::wstring& error) {
    if (error == L"cannot write the dialog policy")
        return l10n::Pick(L"无法保存对话框策略，请检查应用数据目录的写入权限。",
                          L"Could not save the dialog policy; check write access to the app data directory.");
    return error;
}

bool LaunchDialogTest(bool save, std::wstring& error) {
    const std::wstring exe = ModuleExePath();
    const size_t slash = exe.find_last_of(L"\\/");
    const std::wstring directory = slash == std::wstring::npos ? std::wstring() : exe.substr(0, slash);
    std::wstring command = L"\"" + exe + L"\" --dialog-auto-test ";
    command += save ? L"save" : L"open";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        directory.empty() ? nullptr : directory.c_str(), &startup, &info)) {
        error = l10n::Pick(L"无法启动测试对话框。", L"Could not start the test dialog.");
        return false;
    }
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    return true;
}

} // namespace

SettingsController::~SettingsController() {
    Stop();
}

int SettingsController::PageFromName(std::wstring_view name) noexcept {
    if (name == L"index") return 1;
    if (name == L"context") return 2;
    if (name == L"about") return 3;
    if (name == L"duplicates") return 4;
    if (name == L"packs") return 5;
    if (name == L"sysctx") return 6;
    if (name == L"filelist") return 7;
    if (name == L"tabs") return 8;
    if (name == L"startup") return 9;
    if (name == L"fileops") return 10;
    if (name == L"aimcp") return 11;
    if (name == L"ai") return 12;
    if (name == L"shortcuts") return 13;
    if (name == L"enhance") return 14;
    if (name == L"store") return 15;
    return 0;
}

const wchar_t* SettingsController::PageName(int page) noexcept {
    if (page == 1) return L"index";
    if (page == 2) return L"context";
    if (page == 3) return L"about";
    if (page == 4) return L"duplicates";
    if (page == 5) return L"packs";
    if (page == 6) return L"sysctx";
    if (page == 7) return L"filelist";
    if (page == 8) return L"tabs";
    if (page == 9) return L"startup";
    if (page == 10) return L"fileops";
    if (page == 11) return L"aimcp";
    if (page == 12) return L"ai";
    if (page == 13) return L"shortcuts";
    if (page == 14) return L"enhance";
    if (page == 15) return L"store";
    return L"general";
}

void SettingsController::SelectPage(int page) noexcept {
    CancelGlobalSearchHotkeyCapture();
    page_ = std::clamp(page, 0, 15);
    scroll_ = 0.0f;
    nav_scroll_ = 0.0f;
    packs_checked_ = 0;  // re-read the packs when their page opens
}

// ---- 预览增强包 ----------------------------------------------------------------

namespace {

uint64_t DirectoryBytes(const std::wstring& directory, int depth = 0) {
    if (depth > 4) return 0;
    uint64_t total = 0;
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileExW((directory + L"\\*").c_str(), FindExInfoBasic, &data,
                                   FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (find == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!wcscmp(data.cFileName, L".") || !wcscmp(data.cFileName, L"..")) continue;
        if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            total += DirectoryBytes(directory + L"\\" + data.cFileName, depth + 1);
        else
            total += (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return total;
}

bool IsFfmpegExe(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    const std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    return _wcsicmp(name.c_str(), L"ffmpeg.exe") == 0 && packs::IsRegularFile(path);
}

} // namespace

void SettingsController::RefreshPacks() {
    using packs::PackId;
    PackState state;
    state.notice = std::move(packs_.notice);
    state.images_notice = std::move(packs_.images_notice);
    state.raw_notice = std::move(packs_.raw_notice);
    const auto raw = packs::ReadInstalledPack(PackId::Raw);
    state.raw_installed = raw.present;
    state.raw_version = raw.version;
    state.archive_notice = std::move(packs_.archive_notice);
    const auto archive = packs::ReadInstalledPack(PackId::Archives);
    state.archive_installed = archive.present;
    state.archive_version = archive.version;
    state.root = packs::PacksRoot();
    const packs::PackSettings settings = packs::LoadPackSettings();
    state.raw_enabled = settings.enabled[static_cast<uint32_t>(PackId::Raw)];
    state.archive_enabled = settings.enabled[static_cast<uint32_t>(PackId::Archives)];
    state.media_available = kMediaPackRelease.file_count != 0;
    state.images_available = kImagePackRelease.file_count != 0;
    state.raw_available = kRawPackRelease.file_count != 0;
    state.archive_available = kArchivePackRelease.file_count != 0;
    state.transcode_notice = std::move(packs_.transcode_notice);
    const auto transcode = packs::ReadInstalledPack(PackId::Transcode);
    state.transcode_installed = transcode.present;
    state.transcode_version = transcode.version;
    state.transcode_enabled = settings.enabled[static_cast<uint32_t>(PackId::Transcode)];
    state.transcode_available = kTranscodePackRelease.file_count != 0;
    state.enabled = settings.enabled[static_cast<uint32_t>(PackId::Media)];
    state.images_enabled = settings.enabled[static_cast<uint32_t>(PackId::Images)];
    state.use_custom = settings.use_custom_ffmpeg;
    state.custom_path = settings.custom_ffmpeg;
    state.remove_on_uninstall = settings.remove_on_uninstall;
    const packs::InstalledPack media = packs::ReadInstalledPack(PackId::Media);
    state.media_installed = media.present;
    state.version = media.version;
    const packs::InstalledPack images = packs::ReadInstalledPack(PackId::Images);
    state.images_installed = images.present;
    state.images_version = images.version;
    // Packs older than this build's catalog offer 更新到.
    auto update_of = [](const packs::InstalledPack& pack, const PackRelease& release) {
        return pack.present && release.file_count && packs::PackUpdateAvailable(pack.version, release.version)
            ? std::wstring(release.version) : std::wstring();
    };
    state.update_version = update_of(media, kMediaPackRelease);
    state.images_update_version = update_of(images, kImagePackRelease);
    state.raw_update_version = update_of(raw, kRawPackRelease);
    state.archive_update_version = update_of(archive, kArchivePackRelease);
    state.transcode_update_version = update_of(transcode, kTranscodePackRelease);
    state.auto_update = settings.auto_update;
    state.installed = (media.present ? 1u : 0u) + (images.present ? 1u : 0u) + (raw.present ? 1u : 0u) + (archive.present ? 1u : 0u);
    // What the preview host would use, ignoring the on/off switch so the card
    // can still say which FFmpeg it is switching.
    if (state.use_custom) {
        if (IsFfmpegExe(state.custom_path)) state.ffmpeg = 2;
    } else if (media.present) state.ffmpeg = 1;
    wchar_t found[MAX_PATH]{};
    if (SearchPathW(nullptr, L"ffmpeg.exe", nullptr, MAX_PATH, found, nullptr) && IsFfmpegExe(found))
        state.detected_path = found;
    if (!state.root.empty()) state.bytes = DirectoryBytes(state.root);
    packs_ = std::move(state);
    packs_checked_ = GetTickCount64();
    offer_checked_ = 0;
    image_offer_checked_ = 0;
}

namespace {
uint64_t DownloadBytes(const PackRelease& release) {
    uint64_t bytes = 0;
    for (size_t i = 0; i < release.file_count; ++i) bytes += release.files[i].packed_size;
    return bytes;
}

const PackRelease& ReleaseFor(packs::PackId id) {
    switch (id) {
    case packs::PackId::Images: return kImagePackRelease;
    case packs::PackId::Raw: return kRawPackRelease;
    case packs::PackId::Archives: return kArchivePackRelease;
    case packs::PackId::Transcode: return kTranscodePackRelease;
    default: return kMediaPackRelease;
    }
}
} // namespace

void SettingsController::FillMediaPackOffer(ui::MediaPackOffer& offer) {
    const ULONGLONG now = GetTickCount64();
    if (!offer_checked_ || now - offer_checked_ >= 2000) {
        // An installed but switched-off pack is the user's choice: not offered.
        offer_missing_ = kMediaPackRelease.file_count &&
            !packs::ReadInstalledPack(packs::PackId::Media).present &&
            packs::ResolvePack(packs::PackId::Media).source == packs::ToolSource::None;
        offer_checked_ = now ? now : 1;
    }
    offer.installing = media_installer_.running();
    offer.installable = offer_missing_ || offer.installing;
    offer.progress = offer.installing ? media_installer_.progress() : 0.0f;
    offer.download_bytes = DownloadBytes(kMediaPackRelease);
    offer.notice = offer.installing ? std::wstring{} : packs_.notice;
}

void SettingsController::FillImagePackOffer(ui::MediaPackOffer& offer) {
    const ULONGLONG now = GetTickCount64();
    if (!image_offer_checked_ || now - image_offer_checked_ >= 2000) {
        image_offer_missing_ = kImagePackRelease.file_count &&
            !packs::ReadInstalledPack(packs::PackId::Images).present;
        image_offer_checked_ = now ? now : 1;
    }
    offer.installing = image_installer_.running();
    offer.installable = image_offer_missing_ || offer.installing;
    offer.progress = offer.installing ? image_installer_.progress() : 0.0f;
    offer.download_bytes = DownloadBytes(kImagePackRelease);
    offer.notice = offer.installing ? std::wstring{} : packs_.images_notice;
}

const SettingsController::PackState& SettingsController::Packs() {
    if (!packs_checked_ || GetTickCount64() - packs_checked_ >= 2000) RefreshPacks();
    packs_.installing = media_installer_.running();
    packs_.progress = packs_.installing ? media_installer_.progress() : 0.0f;
    packs_.images_installing = image_installer_.running();
    packs_.images_progress = packs_.images_installing ? image_installer_.progress() : 0.0f;
    packs_.raw_installing = raw_installer_.running();
    packs_.raw_progress = packs_.raw_installing ? raw_installer_.progress() : 0.0f;
    packs_.archive_installing = archive_installer_.running();
    packs_.archive_progress = packs_.archive_installing ? archive_installer_.progress() : 0.0f;
    packs_.transcode_installing = transcode_installer_.running();
    packs_.transcode_progress = packs_.transcode_installing ? transcode_installer_.progress() : 0.0f;
    return packs_;
}

PackInstaller& SettingsController::InstallerFor(packs::PackId id) {
    switch (id) {
    case packs::PackId::Images: return image_installer_;
    case packs::PackId::Raw: return raw_installer_;
    case packs::PackId::Archives: return archive_installer_;
    case packs::PackId::Transcode: return transcode_installer_;
    default: return media_installer_;
    }
}

std::wstring& SettingsController::NoticeFor(packs::PackId id) {
    switch (id) {
    case packs::PackId::Images: return packs_.images_notice;
    case packs::PackId::Raw: return packs_.raw_notice;
    case packs::PackId::Archives: return packs_.archive_notice;
    case packs::PackId::Transcode: return packs_.transcode_notice;
    default: return packs_.notice;
    }
}

bool SettingsController::InstallPack(packs::PackId id, HWND notify, bool automatic) {
    const uint32_t index = static_cast<uint32_t>(id);
    const bool replacing = packs::ReadInstalledPack(id).present;
    PackInstaller& installer = InstallerFor(id);
    const PackRelease& release = ReleaseFor(id);
    std::wstring& notice = NoticeFor(id);
    if (installer.running()) {
        installer.Cancel();
        return false;
    }
    notice.clear();
    if (!release.file_count) {
        // No release is advertised until its downloadable files are published.
        notice = l10n::Pick(L"此预览增强包尚未发布下载。",
                            L"This preview pack has not been published for download.");
        diagnostics::DebugLog("pack", L"install unavailable id=" + std::to_wstring(index));
        return false;
    }
    // Replacing an installed pack is an update: TakePackResult keeps the switches.
    updating_[index] = replacing;
    automatic_[index] = false;
    if (!installer.Start(release, notify)) {
        updating_[index] = false;
        {
            wchar_t line[200]{};
            swprintf_s(line, L"install start failed id=%u version=%ls update=%d", index,
                       release.version, replacing ? 1 : 0);
            diagnostics::DebugLog("pack", line);
        }
        return false;
    }
    automatic_[index] = automatic;
    {
        wchar_t line[220]{};
        swprintf_s(line, L"install start id=%u version=%ls update=%d automatic=%d", index,
                   release.version, replacing ? 1 : 0, automatic ? 1 : 0);
        diagnostics::DebugLog("pack", line);
    }
    Packs();
    return false;
}

bool SettingsController::UpdatePack(packs::PackId id, HWND notify) {
    // Only from idle: the button goes away while the download runs, and a
    // late second click must not cancel it.
    if (InstallerFor(id).running() || !packs::ReadInstalledPack(id).present) return false;
    return InstallPack(id, notify);
}

int SettingsController::AutoUpdatePacks(HWND notify) {
    const packs::PackSettings settings = packs::LoadPackSettings();
    if (!settings.auto_update) return 0;
    int started = 0;
    // The transcode pack is large and optional, so it only updates when asked.
    const packs::PackId ids[] = {packs::PackId::Media, packs::PackId::Images,
                                 packs::PackId::Raw, packs::PackId::Archives};
    for (const packs::PackId id : ids) {
        const uint32_t index = static_cast<uint32_t>(id);
        const PackRelease& release = ReleaseFor(id);
        if (update_declined_[index] || !release.file_count || InstallerFor(id).running() ||
            !packs::PackAutoUpdateWanted(id, settings, packs::ReadInstalledPack(id), release.version)) continue;
        automatic_[index] = false;
        InstallPack(id, notify, true);
        if (!automatic_[index]) continue;   // not started
        ++started;
        diagnostics::runtime::Event("pack_auto_update_start", {{"pack", index}});
    }
    return started;
}

bool SettingsController::InstallMediaPack(HWND notify) { return InstallPack(packs::PackId::Media, notify); }
bool SettingsController::InstallImagePack(HWND notify) { return InstallPack(packs::PackId::Images, notify); }

bool SettingsController::TakePackResult(packs::PackId id) {
    DWORD error = ERROR_SUCCESS;
    const PackInstallOutcome outcome = InstallerFor(id).TakeOutcome(error);
    if (outcome == PackInstallOutcome::None) return false;
    const uint32_t index = static_cast<uint32_t>(id);
    const bool update = updating_[index], automatic = automatic_[index];
    updating_[index] = automatic_[index] = false;
    {
        wchar_t line[220]{};
        swprintf_s(line, L"install result id=%u outcome=%u error=%lu update=%d automatic=%d", index,
                   static_cast<unsigned>(outcome), error, update ? 1 : 0, automatic ? 1 : 0);
        diagnostics::DebugLog("pack", line);
    }
    if (automatic) {
        diagnostics::runtime::Event("pack_auto_update_end", {{"pack", index},
            {"outcome", static_cast<uint64_t>(outcome)}, {"error", error}});
    }
    RefreshPacks();
    std::wstring& notice = NoticeFor(id);
    switch (outcome) {
    case PackInstallOutcome::Installed: {
        notice.clear();
        // A first install selects the pack; an update keeps the user's choice.
        if (id == packs::PackId::Media && !update) {
            auto settings = packs::LoadPackSettings();
            settings.use_custom_ffmpeg = false;
            settings.enabled[0] = true;
            if (!packs::SavePackSettings(settings)) {
                notice = l10n::Pick(L"增强包已安装，但未能保存来源设置。请关闭“使用已有 FFmpeg”以切换到增强包。",
                    L"Pack installed, but the source setting could not be saved. Turn off Use existing FFmpeg to select the pack.");
            }
            RefreshPacks();
        }
        // Taken by TakePackRestartPrompt() once the remaining downloads settle.
        // A background update does not interrupt with a restart prompt.
        if (!automatic) pack_just_installed_ = true;
        return true;
    }
    case PackInstallOutcome::Cancelled:
        // Only the card's 取消 ends a job early: for an automatic update that
        // is the answer for this run.
        if (automatic) update_declined_[index] = true;
        notice = l10n::Pick(L"已取消下载。", L"Download cancelled.");
        break;
    default:
        // A background update fails quietly: 更新到 stays, the next check retries.
        if (automatic) break;
        if (error == ERROR_INVALID_DATA) {
            notice = l10n::Pick(L"下载的文件校验失败，已丢弃。请稍后重试。",
                                L"The download did not pass verification and was discarded. Try again later.");
        } else if (error == ERROR_SHARING_VIOLATION) {
            notice = id != packs::PackId::Media
                ? l10n::Pick(L"旧版本的文件正在使用，请稍后再试一次。",
                             L"Files of the old version are in use. Try again in a moment.")
                : l10n::Pick(L"旧版本的文件正在使用。关闭正在播放的视频后再试一次。",
                             L"Files of the old version are in use. Close playing videos and try again.");
        } else if (error == ERROR_NOT_SUPPORTED) {
            notice = l10n::Pick(L"这台电脑缺少解压所需的系统组件，无法安装。",
                                L"This PC lacks the Windows component needed to unpack the download.");
        } else {
            notice = l10n::Pick(L"下载失败，请检查网络后重试。",
                                L"The download failed. Check the connection and try again.");
        }
        break;
    }
    return false;
}

bool SettingsController::TakeMediaPackResult() { return TakePackResult(packs::PackId::Media); }
bool SettingsController::TakeImagePackResult() { return TakePackResult(packs::PackId::Images); }

bool SettingsController::RemovePack(packs::PackId id) {
    if (InstallerFor(id).running()) return false;
    const std::wstring root = packs::PacksRoot();
    if (root.empty()) return false;
    const bool removed = RemovePackTree(root + L"\\" + packs::PackKey(id));
    std::wstring message;
    if (!removed) {
        message = id != packs::PackId::Media
            ? l10n::Pick(L"有文件正在使用，未能全部删除。请稍后再试一次。",
                         L"Some files are in use and were not removed. Try again in a moment.")
            : l10n::Pick(L"有文件正在使用，未能全部删除。关闭正在播放的视频后再试一次。",
                         L"Some files are in use and were not removed. Close playing videos and try again.");
    }
    NoticeFor(id) = std::move(message);
    RefreshPacks();
    return true;
}

bool SettingsController::RemoveMediaPack() { return RemovePack(packs::PackId::Media); }
bool SettingsController::RemoveImagePack() { return RemovePack(packs::PackId::Images); }

namespace {
bool UpdatePackSettings(const std::function<void(packs::PackSettings&)>& change) {
    packs::PackSettings settings = packs::LoadPackSettings();
    change(settings);
    return packs::SavePackSettings(settings);
}
} // namespace

bool SettingsController::ToggleMediaPack() {
    const bool saved = UpdatePackSettings([](packs::PackSettings& s) { s.enabled[0] = !s.enabled[0]; });
    packs_.notice.clear();
    RefreshPacks();
    return saved;
}

bool SettingsController::ToggleImagePack() {
    constexpr uint32_t kImages = static_cast<uint32_t>(packs::PackId::Images);
    const bool saved = UpdatePackSettings([](packs::PackSettings& s) { s.enabled[kImages] = !s.enabled[kImages]; });
    packs_.images_notice.clear();
    RefreshPacks();
    return saved;
}

bool SettingsController::InstallRawPack(HWND notify) { return InstallPack(packs::PackId::Raw, notify); }
bool SettingsController::TakeRawPackResult() { return TakePackResult(packs::PackId::Raw); }
bool SettingsController::RemoveRawPack() { return RemovePack(packs::PackId::Raw); }
bool SettingsController::ToggleRawPack() {
    constexpr uint32_t index = static_cast<uint32_t>(packs::PackId::Raw);
    const bool saved = UpdatePackSettings([](packs::PackSettings& s) { s.enabled[index] = !s.enabled[index]; });
    packs_.raw_notice.clear();
    RefreshPacks();
    return saved;
}

bool SettingsController::InstallArchivePack(HWND notify) { return InstallPack(packs::PackId::Archives, notify); }
bool SettingsController::TakeArchivePackResult() { return TakePackResult(packs::PackId::Archives); }
bool SettingsController::RemoveArchivePack() { return RemovePack(packs::PackId::Archives); }
bool SettingsController::ToggleArchivePack() {
    constexpr uint32_t index = static_cast<uint32_t>(packs::PackId::Archives);
    const bool saved = UpdatePackSettings([](packs::PackSettings& s) { s.enabled[index] = !s.enabled[index]; });
    packs_.archive_notice.clear();
    RefreshPacks();
    return saved;
}

bool SettingsController::InstallTranscodePack(HWND notify) { return InstallPack(packs::PackId::Transcode, notify); }
bool SettingsController::TakeTranscodePackResult() { return TakePackResult(packs::PackId::Transcode); }

bool SettingsController::TakePackRestartPrompt() {
    if (!pack_just_installed_) return false;
    const PackState& state = Packs();
    // Hold the prompt until every download has landed: a restart now would cut the
    // remaining ones short, and "all packs are ready" would not be true yet.
    if (state.installing || state.images_installing || state.raw_installing ||
        state.archive_installing || state.transcode_installing)
        return false;
    pack_just_installed_ = false;
    return true;
}
bool SettingsController::RemoveTranscodePack() { return RemovePack(packs::PackId::Transcode); }
bool SettingsController::ToggleTranscodePack() {
    constexpr uint32_t index = static_cast<uint32_t>(packs::PackId::Transcode);
    const bool saved = UpdatePackSettings([](packs::PackSettings& s) { s.enabled[index] = !s.enabled[index]; });
    packs_.transcode_notice.clear();
    RefreshPacks();
    return saved;
}

bool SettingsController::ToggleCustomFfmpeg() {
    const std::wstring detected = Packs().detected_path;
    const bool saved = UpdatePackSettings([&](packs::PackSettings& s) {
        s.use_custom_ffmpeg = !s.use_custom_ffmpeg;
        if (s.use_custom_ffmpeg) s.enabled[0] = true;
        if (s.use_custom_ffmpeg && !packs::IsRegularFile(s.custom_ffmpeg) && !detected.empty())
            s.custom_ffmpeg = detected;
    });
    packs_.notice = saved ? std::wstring{} : l10n::Pick(L"无法保存 FFmpeg 来源设置，请重试。",
        L"Could not save the FFmpeg source setting. Try again.");
    RefreshPacks();
    return saved;
}

bool SettingsController::SetCustomFfmpeg(const std::wstring& path) {
    if (!IsFfmpegExe(path)) {
        packs_.notice = l10n::Pick(L"请选择名为 ffmpeg.exe 的程序。", L"Choose the program named ffmpeg.exe.");
        return false;
    }
    const bool saved = UpdatePackSettings([&](packs::PackSettings& s) {
        s.custom_ffmpeg = path;
        s.use_custom_ffmpeg = true;
        s.enabled[0] = true;
    });
    packs_.notice = saved ? std::wstring{} : l10n::Pick(L"无法保存 FFmpeg 来源设置，请重试。",
        L"Could not save the FFmpeg source setting. Try again.");
    RefreshPacks();
    return saved;
}

bool SettingsController::UseDetectedFfmpeg() {
    const std::wstring detected = Packs().detected_path;
    return !detected.empty() && SetCustomFfmpeg(detected);
}

void SettingsController::ToggleRemovePacksOnUninstall() {
    UpdatePackSettings([](packs::PackSettings& s) { s.remove_on_uninstall = !s.remove_on_uninstall; });
    RefreshPacks();
}

void SettingsController::ToggleAutoUpdatePacks() {
    UpdatePackSettings([](packs::PackSettings& s) { s.auto_update = !s.auto_update; });
    RefreshPacks();
}

void SettingsController::SetScroll(float value, float maximum) noexcept {
    scroll_ = std::clamp(value, 0.0f, (std::max)(0.0f, maximum));
}

void SettingsController::ScrollBy(float delta, float scale, float maximum) noexcept {
    SetScroll(scroll_ - delta / 120.0f * 48.0f * scale, maximum);
}

bool SettingsController::VolumePending(std::wstring_view id) const {
    std::lock_guard<std::mutex> lock(task_state_->mutex);
    return task_state_->pending_volume == id;
}

bool SettingsController::network_pending() const noexcept {
    std::lock_guard<std::mutex> lock(task_state_->mutex);
    return task_state_->network_pending;
}

bool SettingsController::diagnostics_pending() const noexcept {
    std::lock_guard<std::mutex> lock(task_state_->mutex);
    return task_state_->diagnostics_pending;
}

bool SettingsController::migration_pending() const noexcept {
    std::lock_guard<std::mutex> lock(task_state_->mutex);
    return task_state_->migration_pending;
}

bool SettingsController::StartTask(SettingsTask task, SettingsTaskOperation operation,
                                   SettingsTaskCompletion completion) {
    if (!operation || !completion) return false;

    std::lock_guard<std::mutex> workers_lock(workers_mutex_);
    if (stopping_) return false;

    const bool network = IsNetworkTask(task.kind);
    {
        std::lock_guard<std::mutex> state_lock(task_state_->mutex);
        if (network) {
            if (task_state_->network_pending) return false;
            task_state_->network_pending = true;
        } else {
            if (task_state_->local_pending ||
                (task.kind == SettingsTaskKind::Volume && task.key.empty()) ||
                (task.kind == SettingsTaskKind::Exclude && task.path.empty())) return false;
            task_state_->local_pending = true;
            task_state_->migration_pending = task.kind == SettingsTaskKind::ConfigureIndexPath;
            task_state_->diagnostics_pending =
                task.kind == SettingsTaskKind::DiagnosticsExport;
            if (task.kind == SettingsTaskKind::Volume)
                task_state_->pending_volume = task.key;
        }
    }

    // The operation and callback are deliberately moved into the worker. The
    // UI remains responsible only for posting the result back to its window.
    const auto state = task_state_;
    try {
        workers_.emplace_back([state, task = std::move(task), operation = std::move(operation),
                 completion = std::move(completion), network]() mutable {
        SettingsTaskResult result;
        result.task = task;
        try {
            result.ok = operation(task, result.error);
        } catch (...) {
            result.ok = false;
            if (result.error.empty()) result.error = l10n::Get(l10n::StringId::SettingsAborted).c_str();
        }

        if (network) {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->network_pending = false;
        } else {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->local_pending = false;
            state->migration_pending = false;
            state->diagnostics_pending = false;
            if (task.kind == SettingsTaskKind::Volume)
                state->pending_volume.clear();
        }
        completion(std::move(result));
        });
    } catch (...) {
        std::lock_guard<std::mutex> state_lock(state->mutex);
        if (network) state->network_pending = false;
        else {
            state->local_pending = false;
            state->migration_pending = false;
            state->diagnostics_pending = false;
            state->pending_volume.clear();
        }
        return false;
    }
    return true;
}

bool SettingsController::StartUiTask(SettingsTask task) {
    if (!ui_.task_completion) return false;
    auto* network = network_;
    const auto diagnostics_export = ui_.export_diagnostics;
    if (IsNetworkTask(task.kind) && !network) return false;
    return StartTask(std::move(task), [network, diagnostics_export](
                                      const SettingsTask& value, std::wstring& error) {
        switch (value.kind) {
        case SettingsTaskKind::Volume:
            return index::IndexClient::ConfigureVolumeElevated(value.key, value.enabled);
        case SettingsTaskKind::Exclude:
            return index::IndexClient::ConfigureExcludePathElevated(value.path, value.enabled);
        case SettingsTaskKind::SystemExclusion:
            return index::IndexClient::ConfigureSystemExclusionElevated(value.key, value.enabled);
        case SettingsTaskKind::InstallService: {
            DWORD code = 0;
            if (index::IndexClient::InstallServiceElevated(&code)) return true;
            if (code == index::kIndexDirectoryNotPrivate) {
                error = l10n::Get(l10n::StringId::SettingsIndexDirNotPrivate);
                return false;
            }
            wchar_t detail[512]{};
            FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                nullptr, code, 0, detail, ARRAYSIZE(detail), nullptr);
            error = L"(" + std::to_wstring(code) + L") " + (detail[0]
                ? std::wstring(detail) : l10n::Get(l10n::StringId::SettingsServiceStartError));
            while (!error.empty() && (error.back() == L'\r' || error.back() == L'\n'))
                error.pop_back();
            return false;
        }
        case SettingsTaskKind::RebuildIndex:
            return index::IndexClient::RebuildElevated();
        case SettingsTaskKind::ConfigureIndexPath:
            return index::IndexClient::ConfigureIndexPathElevated(value.path, &error);
        case SettingsTaskKind::NetworkAdd:
            return network->AddRoot(value.path, &error);
        case SettingsTaskKind::NetworkRemove:
            return network->RemoveRoot(value.path, &error);
        case SettingsTaskKind::NetworkRebuild:
            network->Rebuild();
            return true;
        case SettingsTaskKind::DiagnosticsExport:
            return diagnostics_export &&
                diagnostics_export(value.path, value.enabled, error);
        }
        return false;
    }, ui_.task_completion);
}

SettingsTaskEffect SettingsController::CompleteTask(const SettingsTaskResult& result,
                                                    bool service_installed) {
    SettingsTaskEffect effect;
    if (result.task.kind == SettingsTaskKind::ConfigureIndexPath) effect.refresh_index = true;
    if (result.ok) {
        error_.clear();
        if (result.task.kind == SettingsTaskKind::NetworkAdd && result.task.pin)
            effect.pin_network = result.task.path;
        if (result.task.kind == SettingsTaskKind::DiagnosticsExport)
            effect.open_path = result.task.path;
        if (!IsNetworkTask(result.task.kind) &&
            result.task.kind != SettingsTaskKind::DiagnosticsExport) {
            service_installed_ = service_installed;
            effect.refresh_index = true;
        }
        return effect;
    }

    if (!result.error.empty()) {
        error_ = result.error;
    } else if (result.task.kind == SettingsTaskKind::InstallService) {
        error_ = result.error.empty()
            ? l10n::Get(l10n::StringId::SettingsServiceError).c_str()
            : result.error;
    } else if (result.task.kind == SettingsTaskKind::NetworkRemove) {
        error_ = l10n::Get(l10n::StringId::SettingsRemoveServerError).c_str();
    } else if (IsNetworkTask(result.task.kind)) {
        error_ = l10n::Get(l10n::StringId::SettingsAddServerError).c_str();
    } else {
        error_ = l10n::Get(l10n::StringId::SettingsOperationError).c_str();
    }
    return effect;
}

SystemCtxModel& SettingsController::SystemCtx() {
    if (!sysctx_) sysctx_ = std::make_shared<SystemCtxModel>();
    return *sysctx_;
}

void SettingsController::BindUi(AppPrefs& prefs, ContextMenuPrefs& context,
                                index::IndexClient& index,
                                index::NetworkAgentClient& network,
                                UiCallbacks callbacks) {
    prefs_ = &prefs;
    context_ = &context;
    index_ = &index;
    network_ = &network;
    ui_ = std::move(callbacks);
}

void SettingsController::ResetUi() noexcept {
    CancelGlobalSearchHotkeyCapture();
    prefs_ = nullptr;
    context_ = nullptr;
    index_ = nullptr;
    network_ = nullptr;
    ui_ = {};
}

void SettingsController::Apply(SettingsEffect effect) const {
    if (effect != SettingsEffect::None && ui_.apply_effects) ui_.apply_effects(effect);
}

void SettingsController::SaveAndApply(SettingsEffect effect) const {
    if (!prefs_->Save() && ui_.show_error)
        ui_.show_error(l10n::HantText(prefs_->load_failed ?
            l10n::Pick(L"原设置未能读取，已阻止覆盖。请关闭后重试打开 鹿铃。",
                L"The original settings could not be read. Saving is blocked to protect them. Restart Luling to retry.") :
            l10n::Pick(L"设置未能保存，重启后可能恢复原值。",
                L"Settings could not be saved and may revert after a restart.")));
    Apply(effect);
}

void SettingsController::WindowEffect(std::wstring_view effect_id) {
    if (!compat::ModernWindows() && effect_id != L"none") return;
    static constexpr std::wstring_view ids[] = {
        L"none", L"acrylic-material", L"mica", L"mica-alt"
    };
    if (!prefs_ || prefs_->window_effect == effect_id ||
        std::find(std::begin(ids), std::end(ids), effect_id) == std::end(ids)) return;
    prefs_->window_effect.assign(effect_id);
    SaveAndApply(SettingsEffect::WindowMaterial);
}

void SettingsController::AccentChoice(bool system_choice, uint32_t rgb) {
    if (!prefs_) return;
    std::wstring next;
    if (!system_choice) {
        wchar_t hex[8]{};
        swprintf_s(hex, L"%06X", rgb & 0xFFFFFFu);
        next = hex;
    }
    if (prefs_->accent_rgb == next && prefs_->accent_follow_system == system_choice) return;
    prefs_->accent_rgb = std::move(next);
    prefs_->accent_follow_system = system_choice;
    SaveAndApply(SettingsEffect::Accent);
}

void SettingsController::TextColor(int index, int rgb) {
    if (!prefs_ || (index != 0 && index != 1)) return;
    int& target = index == 0 ? prefs_->text_color : prefs_->text_color_secondary;
    if (rgb < 0 || rgb > 0xFFFFFF) rgb = -1;
    if (target == rgb) return;
    target = rgb;
    SaveAndApply(SettingsEffect::TextColor);
}

void SettingsController::RowHeight(int index) {
    static constexpr int values[] = {28, 34, 40};
    if (prefs_ && SelectValue(index, values, prefs_->row_height))
        SaveAndApply(SettingsEffect::RowHeight);
}

void SettingsController::MtimeStyle(int index) {
    static constexpr int values[] = {0, 1, 2, 3};
    if (prefs_ && SelectValue(index, values, prefs_->mtime_style))
        SaveAndApply(SettingsEffect::None);
}

void SettingsController::MtimeMarkDays(int index) {
    static constexpr int values[] = {1, 3, 7, 30};
    if (prefs_ && SelectValue(index, values, prefs_->mtime_days))
        SaveAndApply(SettingsEffect::None);
}

void SettingsController::MtimePalette(int index) {
    static constexpr int values[] = {0, 1, 2, 3, 4, 5, 6};
    if (prefs_ && SelectValue(index, values, prefs_->mtime_palette))
        SaveAndApply(SettingsEffect::None);
}

void SettingsController::MtimeCustomColor(uint32_t rgb) {
    if (!prefs_) return;
    wchar_t hex[8]{};
    swprintf_s(hex, L"%06X", rgb & 0xFFFFFFu);
    prefs_->mtime_custom_rgb = hex;
    prefs_->mtime_palette = 6;
    SaveAndApply(SettingsEffect::None);
}

void SettingsController::FolderSort(int index) {
    static constexpr int values[] = {0, 1, 2};
    if (prefs_ && SelectValue(index, values, prefs_->folder_sort_mode))
        SaveAndApply(SettingsEffect::FolderSort);
}

void SettingsController::DetailsColumns(uint32_t mask) {
    mask = ui::NormalizeDetailsColumns(mask);
    if (!prefs_ || prefs_->details_columns == mask) return;
    prefs_->details_columns = mask;
    SaveAndApply(SettingsEffect::ListStyle);
}

// Startup and new-tab locations are read when they are used; nothing to apply.
void SettingsController::StartupOpen(int index) {
    static constexpr int values[] = {0, 1};
    if (prefs_ && SelectValue(index, values, prefs_->startup_open))
        SaveAndApply(SettingsEffect::None);
}

void SettingsController::NotifyIcon(int index) {
    static constexpr int values[] = {0, 1, 2};
    if (prefs_ && SelectValue(index, values, prefs_->notify_icon_mode))
        SaveAndApply(SettingsEffect::TrayVisibility);
}

void SettingsController::NewTabOpen(int index) {
    static constexpr int values[] = {0, 1};
    if (prefs_ && SelectValue(index, values, prefs_->new_tab_open))
        SaveAndApply(SettingsEffect::None);
}

void SettingsController::BlankClick(int index) {
    static constexpr int values[] = {kBlankClickOff, kBlankClickBack, kBlankClickUp};
    if (prefs_ && SelectValue(index, values, prefs_->blank_click_action))
        SaveAndApply(SettingsEffect::None);
}

void SettingsController::Collision(int index) {
    static constexpr int values[] = {0, 1, 2};
    if (prefs_ && SelectValue(index, values, prefs_->collision_policy))
        SaveAndApply(SettingsEffect::None);
}

void SettingsController::HomeFolder(int action) {
    if (!prefs_) return;
    if (action == 0) {
        std::wstring path;
        if (!ui_.pick_folder ||
            !ui_.pick_folder(path, l10n::Get(l10n::StringId::SettingsHomeFolderTitle).c_str()) ||
            path.empty() || path == prefs_->home_folder) return;
        prefs_->home_folder = std::move(path);
    } else if (action == 1 && !prefs_->home_folder.empty()) {
        prefs_->home_folder.clear();
    } else {
        return;
    }
    SaveAndApply(SettingsEffect::None);
}

void SettingsController::TextRendering(int index) {
    static constexpr int values[] = {0, 1, 2};
    if (prefs_ && SelectValue(index, values, prefs_->text_render))
        SaveAndApply(SettingsEffect::TextRendering);
}

void SettingsController::UiFontSize(int index) {
    static constexpr int values[] = {90, 100, 112, 125};
    if (prefs_ && SelectValue(index, values, prefs_->ui_font_scale))
        SaveAndApply(SettingsEffect::UiFontSize);
}

void SettingsController::TrayIconSize(int index) {
    static constexpr int values[] = {40, 48, 56};
    if (prefs_ && SelectValue(index, values, prefs_->tray_icon_size))
        SaveAndApply(SettingsEffect::TrayDeckIcon);
}

// Both only change how the next frame is painted; the caller invalidates.
// Values snap to the former preset levels unless Shift is held.
bool SettingsController::SliderValue(int which, int value) {
    if (!prefs_ || which < 0 || which > 4) return false;
    if (which >= 2) {
        // Appearance › 主题色 › 自定义颜色: hue / saturation / lightness.
        int& target = which == 2 ? prefs_->accent_h
                    : which == 3 ? prefs_->accent_s : prefs_->accent_l;
        const int max_value = which == 2 ? 359 : 100;
        value = std::clamp(value, 0, max_value);
        if (target == value) return false;
        target = value;
        const uint32_t rgb = luling::hsl::RgbFromHsl(prefs_->accent_h, prefs_->accent_s,
                                                     prefs_->accent_l);
        wchar_t hex[8]{};
        swprintf_s(hex, L"%06X", rgb & 0xFFFFFFu);
        prefs_->accent_rgb = hex;
        prefs_->accent_follow_system = false;
        Apply(SettingsEffect::Accent); // live; EndSlider saves once
        return true;
    }
    const bool snap = GetKeyState(VK_SHIFT) >= 0;
    int& target = which == 0 ? prefs_->wallpaper_look : prefs_->wallpaper_blur;
    value = std::clamp(value, 0, which == 0 ? 90 : 40);
    if (snap) {
        static constexpr int kLook[] = {25, 50, 75};
        static constexpr int kBlur[] = {14, 28};
        if (which == 0) {
            for (int level : kLook) if (std::abs(value - level) <= 2) value = level;
        } else {
            for (int level : kBlur) if (std::abs(value - level) <= 1) value = level;
        }
    }
    if (target == value) return false;
    target = value;
    return true;
}

void SettingsController::BeginMenuDrag(int item, float pos, float grab) noexcept {
    menu_drag_item_ = item;
    menu_drag_live_ = false;
    menu_drag_start_ = menu_drag_pos_ = pos;
    menu_drag_grab_ = grab;
}

bool SettingsController::MenuDragMove(float pos) noexcept {
    if (menu_drag_item_ < 0) return false;
    if (!menu_drag_live_ && std::fabs(pos - menu_drag_start_) < 3.0f) return false;
    menu_drag_live_ = true;
    menu_drag_pos_ = pos;
    return true;
}

void SettingsController::SetMenuOrder(const BuiltinMenuOrder& order) {
    if (!context_) return;
    const auto surface = context_tab_ == 1 ? BuiltinMenuSurface::Background
                       : context_tab_ == 2 ? BuiltinMenuSurface::RowButtons : BuiltinMenuSurface::Item;
    context_->SetBuiltinOrder(surface, order);
    context_->Save();
    if (surface == BuiltinMenuSurface::RowButtons) Apply(SettingsEffect::ListStyle);
}

void SettingsController::BeginContextDrag(int row, float pos, float grab) noexcept {
    context_drag_row_ = row;
    context_drag_live_ = false;
    context_drag_start_ = context_drag_pos_ = pos;
    context_drag_grab_ = grab;
}

bool SettingsController::ContextDragMove(float pos) noexcept {
    if (context_drag_row_ < 0) return false;
    // A few pixels of slack keeps a plain click on the switch from starting a drag.
    if (!context_drag_live_ && std::fabs(pos - context_drag_start_) < 4.0f) return false;
    context_drag_live_ = true;
    context_drag_pos_ = pos;
    return true;
}

void SettingsController::SetContextOrder(const std::vector<std::wstring>& keys) {
    if (!context_ || keys.empty()) return;
    context_->SetComOrder(keys);
    context_->Save();
}

void SettingsController::EndSlider() {
    if (slider_drag_ < 0) return;
    slider_drag_ = -1;
    if (prefs_) prefs_->Save();
}

void SettingsController::Language(std::wstring_view language_id) {
    static constexpr std::wstring_view ids[] = {L"system", L"zh-CN", L"zh-TW", L"en-US"};
    if (!prefs_ || prefs_->language == language_id ||
        std::find(std::begin(ids), std::end(ids), language_id) == std::end(ids)) return;
    prefs_->language.assign(language_id);
    SaveAndApply(SettingsEffect::Language);
}

void SettingsController::Wallpaper(int action) {
    if (!prefs_ || !ui_.apply_effects) return;
    std::wstring path;
    if (action == 0 && ui_.pick_image && ui_.pick_image(path)) {
        if (!path.empty()) {
            if (prefs_->StoreBackgroundImage(path)) Apply(SettingsEffect::WindowMaterial);
            else if (ui_.show_error) ui_.show_error(l10n::HantText(l10n::Pick(
                L"新壁纸未能保存，已保留原壁纸。", L"The new wallpaper could not be saved. The previous wallpaper was kept.")));
        }
    } else if (action == 1 && !prefs_->background_image.empty()) {
        prefs_->ClearBackgroundImage();
        SaveAndApply(SettingsEffect::WindowMaterial);
    }
}

void SettingsController::ChangeTrackingDays(int days) {
    if (!prefs_ || (days != 1 && days != 3 && days != 7) ||
        prefs_->change_tracking_days == days) return;
    prefs_->change_tracking_days = days;
    SaveAndApply(SettingsEffect::ChangeTracking);
}

bool SettingsController::CaptureGlobalSearchHotkey(uint32_t key, uint32_t modifiers) {
    if (!global_search_capturing_) return false;
    if (key == VK_ESCAPE) { CancelGlobalSearchHotkeyCapture(); return true; }
    if (key == VK_CONTROL || key == VK_MENU || key == VK_SHIFT || key == VK_LWIN || key == VK_RWIN ||
        (key >= VK_LSHIFT && key <= VK_RMENU)) return true;
    if (!prefs_) return true;
    if (modifiers == 0 || (modifiers & ~15u) || key == 0 || key > 254) {
        global_search_error_ = l10n::Get(l10n::StringId::GlobalSearchInvalid);
        return true;
    }
    const auto previous_modifiers = prefs_->global_search_modifiers;
    const auto previous_key = prefs_->global_search_key;
    prefs_->global_search_modifiers = modifiers;
    prefs_->global_search_key = key;
    if (!prefs_->Save()) {
        prefs_->global_search_modifiers = previous_modifiers;
        prefs_->global_search_key = previous_key;
        global_search_error_ = l10n::Get(l10n::StringId::GlobalSearchSaveFailed);
        return true;
    }
    global_search_capturing_ = false;
    global_search_error_.clear();
    Apply(SettingsEffect::GlobalSearch);
    return true;
}

std::wstring SettingsController::GlobalSearchHotkeyText() const {
    if (!prefs_) return L"Alt + Space";
    std::wstring text;
    const auto modifiers = prefs_->global_search_modifiers;
    if (modifiers & MOD_CONTROL) text += L"Ctrl + ";
    if (modifiers & MOD_ALT) text += L"Alt + ";
    if (modifiers & MOD_SHIFT) text += L"Shift + ";
    if (modifiers & MOD_WIN) text += L"Win + ";
    const UINT key = prefs_->global_search_key;
    LONG scan = static_cast<LONG>(MapVirtualKeyW(key, MAPVK_VK_TO_VSC) << 16);
    if (key == VK_LEFT || key == VK_RIGHT || key == VK_UP || key == VK_DOWN ||
        key == VK_PRIOR || key == VK_NEXT || key == VK_END || key == VK_HOME ||
        key == VK_INSERT || key == VK_DELETE || key == VK_DIVIDE || key == VK_NUMLOCK) scan |= 1 << 24;
    wchar_t name[128]{};
    if (GetKeyNameTextW(scan, name, 128)) text += name;
    else text += L"VK " + std::to_wstring(key);
    return text;
}

bool SettingsController::IntegrationCanRestore() const noexcept {
    return prefs_ && (prefs_->integration_enabled || prefs_->open_folders_in_luling ||
        prefs_->take_over_win_e || prefs_->take_over_this_pc || prefs_->integration_residual ||
        IntegrationCanRetry());
}

int SettingsController::IntegrationState() const noexcept {
    if (!prefs_) return 0;
    if (IntegrationCanRetry()) return 3;
    const auto& p = *prefs_;
    if (p.integration_incomplete) return 2;
    const bool active = p.open_folders_in_luling || p.take_over_win_e || p.take_over_this_pc ||
        p.integration_residual;
    if (!p.integration_enabled) return active ? 2 : 0;
    if (p.open_folders_in_luling != p.integration_folders ||
        p.take_over_win_e != p.integration_win_e || p.take_over_this_pc != p.integration_this_pc)
        return 2;
    return active || p.take_over_explorer_windows ? 1 : 0;
}

std::wstring SettingsController::IntegrationSummary() const {
    // Only problem details are surfaced; the status pill and checkboxes describe healthy states.
    if (!prefs_) return {};
    if (IntegrationCanRetry()) {
        std::wstring message;
        if (!integration_error_.empty())
            message = std::wstring(l10n::Pick(L"没能设置：", L"Could not apply: ")) + integration_error_ +
                l10n::Pick(L"。可能被安全软件拦截，可以重试。", L". Security software may have blocked it; try again.");
        if (integration_save_failed_) {
            if (!message.empty()) message += L" ";
            message += l10n::Pick(L"你的选择没能保存，重启后可能变回原来的设置。",
                L"Your choices could not be saved and may revert after a restart.");
        }
        return message;
    }
    if (IntegrationState() == 2) return l10n::Get(l10n::StringId::IntegrationDriftDesc);
    return {};
}

void SettingsController::IntegrationAction(int index) {
    if (!prefs_ || index < 0 || index > 6) return;
    if (ui_.integration_changing) ui_.integration_changing();
    auto& p = *prefs_;
    p.integration_configured = true;
    if (index == 0) p.integration_enabled = !p.integration_enabled;
    else if (index == 1) {
        p.integration_folders = !p.integration_folders;
        // The Explorer-window takeover follows folder integration until the
        // user turns that row off themselves.
        if (p.integration_folders && !p.take_over_explorer_windows_set)
            p.take_over_explorer_windows = true;
    } else if (index == 2) p.integration_win_e = !p.integration_win_e;
    else if (index == 3) p.integration_this_pc = !p.integration_this_pc;
    else if (index == 4) {
        p.take_over_explorer_windows = !p.take_over_explorer_windows;
        p.take_over_explorer_windows_set = true;
    } else if (index == 6) p.integration_enabled = false;
    // Editing a disabled integration only changes the saved selection.
    if (p.integration_enabled || index == 0 || index == 5 || index == 6) {
        integration_error_.clear();
        auto failed = [&](const wchar_t* label) {
            if (!integration_error_.empty()) integration_error_ += l10n::Pick(L"、", L", ");
            integration_error_ += label;
        };
        if ((index == 5 || index == 6) && HasLegacyShellIntegrationResidue() &&
            !RepairLegacyShellIntegrationResidue())
            failed(l10n::Pick(L"旧版资源管理器关联", L"Legacy Explorer associations"));
        if (!p.ApplyFolderOpen(p.integration_enabled && p.integration_folders))
            failed(l10n::Pick(L"文件夹和磁盘", L"Folders and drives"));
        if (!p.ApplyWinE(p.integration_enabled && p.integration_win_e))
            failed(L"Win + E");
        if (!ApplyThisPcOpen(p, p.integration_enabled && p.integration_this_pc))
            failed(l10n::Pick(L"桌面上的「此电脑」", L"This PC on the desktop"));
    }
    integration_save_failed_ = !p.Save();
    if (ui_.integration_changed) ui_.integration_changed();
    Apply(SettingsEffect::None);
}

void SettingsController::DialogAutoAction(int index) {
    if (!prefs_) return;
    if (index >= 100) {
        const auto& apps = DialogAutoUsage().apps;
        const size_t row = static_cast<size_t>(index - 100);
        if (row < apps.size()) {
            std::wstring error;
            if (!RestoreDialogAutoApp(apps[row].exe, error) && !error.empty())
                dialog_auto_note_ = DialogPolicyError(error);
            else
                dialog_auto_note_.clear();
        }
        dialog_auto_usage_tick_ = 0;
        Apply(SettingsEffect::None);
        return;
    }
    if (index == 3) {
        std::wstring error;
        if (!SetDialogAutoCompat(!DialogAutoUsage().compat, error) && !error.empty())
            dialog_auto_note_ = DialogPolicyError(error);
        else
            dialog_auto_note_.clear();
        dialog_auto_usage_tick_ = 0;
        Apply(SettingsEffect::None);
        return;
    }
    if (index == 4 || index == 5) {
        std::wstring error;
        if (!LaunchDialogTest(index == 5, error))
            dialog_auto_note_ = error;
        else
            dialog_auto_note_ = l10n::Get(l10n::StringId::DialogAutoTestHint);
        Apply(SettingsEffect::None);
        return;
    }
    if (index == 6) {
        const bool on = !DialogAutoUsage().recording;
        std::wstring error;
        if (!SetDialogAutoRecording(on, error) && !error.empty())
            dialog_auto_note_ = DialogPolicyError(error);
        else
            dialog_auto_note_ = on ? l10n::Get(l10n::StringId::DialogAutoNoteRecording) : L"";
        dialog_auto_usage_tick_ = 0;
        Apply(SettingsEffect::None);
        return;
    }
    if (index == 7) {
        std::wstring path;
        std::wstring error;
        if (ExportDialogAutoReport(path, error)) {
            wchar_t note[1024]{};
            swprintf_s(note, l10n::Get(l10n::StringId::DialogAutoNoteExported).c_str(),
                       path.c_str());
            dialog_auto_note_ = note;
        } else {
            dialog_auto_note_ = error;
        }
        Apply(SettingsEffect::None);
        return;
    }
    if (index == 8) {
        dialog_auto_usage_tick_ = 0;
        dialog_auto_note_.clear();
        Apply(SettingsEffect::None);
        return;
    }

    if (index == 0) prefs_->dialog_takeover = !prefs_->dialog_takeover;
    else if (index == 2) prefs_->dialog_takeover = false;
    // index 1 is "apply again": keep the saved choice and repair the
    // registration (rebind after a version change, or clean a stale key).
    dialog_auto_note_.clear();
    dialog_auto_error_.clear();
    std::wstring error;
    if (!ApplyDialogTakeover(prefs_->dialog_takeover, error) && !error.empty()) {
        const auto foreign = dialog_auto::DetectForeignBridge();
        dialog_auto_error_ =
            foreign.active
                ? l10n::Get(foreign.stale
                                ? l10n::StringId::DialogAutoConflictStale
                                : foreign.product == L"Pulse"
                                      ? l10n::StringId::DialogAutoConflictPulse
                                      : l10n::StringId::DialogAutoConflictOther)
                : error;
    }
    if (!prefs_->Save() && prefs_->dialog_takeover && dialog_auto_error_.empty())
        dialog_auto_error_ = l10n::Pick(L"设置没能保存。", L"The setting could not be saved.");
    Apply(SettingsEffect::None);
}

const DialogUsageSnapshot& SettingsController::DialogAutoUsage() {
    const unsigned long long now = GetTickCount64();
    if (!dialog_auto_usage_tick_ || now - dialog_auto_usage_tick_ > 2000) {
        dialog_auto_usage_ = LoadDialogUsage();
        dialog_auto_usage_tick_ = now;
    }
    return dialog_auto_usage_;
}

int SettingsController::DialogAutoState() const noexcept {
    if (!prefs_) return 0;
    const auto state = dialog_auto::Inspect();
    if (!dialog_auto_error_.empty() || state.status == dialog_auto::Status::Conflict ||
        state.status == dialog_auto::Status::ForeignBridge)
        return 3;
    if (prefs_->dialog_takeover)
        return state.status == dialog_auto::Status::Enabled ? 1 : 2;
    return state.status == dialog_auto::Status::Disabled ? 0 : 2;
}

std::wstring SettingsController::DialogAutoSummary() const {
    const auto state = dialog_auto::Inspect();
    if (state.status == dialog_auto::Status::ForeignBridge) {
        const auto foreign = dialog_auto::DetectForeignBridge();
        if (foreign.stale) return l10n::Get(l10n::StringId::DialogAutoConflictStale);
        return l10n::Get(state.detail == L"Pulse" ? l10n::StringId::DialogAutoConflictPulse
                                                  : l10n::StringId::DialogAutoConflictOther);
    }
    if (!dialog_auto_error_.empty()) return dialog_auto_error_;
    switch (state.status) {
        case dialog_auto::Status::Conflict:
            return l10n::Get(l10n::StringId::DialogAutoConflictOther);
        case dialog_auto::Status::MissingDll:
            return l10n::Pick(L"接管组件缺失，请重新安装鹿铃。",
                              L"The takeover component is missing; reinstall Luling.");
        case dialog_auto::Status::PathMismatch:
            return l10n::Pick(L"接管指向了另一个版本，可以重新应用。",
                              L"The takeover points at another build; apply it again.");
        default:
            break;
    }
    if (prefs_ && prefs_->dialog_takeover) {
        const auto& last = dialog_auto::LastError();
        if (!last.empty()) {
            if (last.find(L"Pulse") != std::wstring::npos) {
                const auto foreign = dialog_auto::DetectForeignBridge();
                return l10n::Get(foreign.stale ? l10n::StringId::DialogAutoConflictStale
                                               : l10n::StringId::DialogAutoConflictPulse);
            }
            if (last.find(L"dialog bridge") != std::wstring::npos)
                return l10n::Get(l10n::StringId::DialogAutoConflictOther);
            return last;
        }
    }
    return {};
}

bool SettingsController::DialogAutoCanRetry() const noexcept {
    return prefs_ && (prefs_->dialog_takeover || !dialog_auto_error_.empty());
}

bool SettingsController::DialogAutoCanRestore() const noexcept {
    return prefs_ && dialog_auto::Inspect().status != dialog_auto::Status::Disabled;
}

void SettingsController::ToggleUi(int index) {
    if (!prefs_ || !context_) return;
    if (index == 1) {
        prefs_->ApplyLaunchOnStartup(!prefs_->launch_on_startup);
        SaveAndApply(SettingsEffect::None);
    } else if (index == 2) {
        prefs_->keep_running_on_close = !prefs_->keep_running_on_close;
        SaveAndApply(SettingsEffect::TrayVisibility);
    } else if (index == 3) {
        IntegrationAction(1);
    } else if (index == 4) {
        prefs_->show_status_performance = !prefs_->show_status_performance;
        SaveAndApply(SettingsEffect::StatusBarPerformance);
    } else if (index == 5) {
        prefs_->show_hidden_files = !prefs_->show_hidden_files;
        SaveAndApply(SettingsEffect::FileVisibility);
    } else if (index == 16) {
        prefs_->show_protected_os_files = !prefs_->show_protected_os_files;
        SaveAndApply(SettingsEffect::FileVisibility);
    } else if (index == 6) {
        prefs_->show_pinned_tab_names = !prefs_->show_pinned_tab_names;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 20) {
        IntegrationAction(2);
    } else if (index == 28) {
        IntegrationAction(0);
    } else if (index == 29) {
        IntegrationAction(3);
    } else if (index == 30) {
        IntegrationAction(4);
    } else if (index == 31) {
        // app_updates.cpp reads it on every tick; turning it back on checks right away
        // because the skipped interval has already elapsed.
        prefs_->auto_check_updates = !prefs_->auto_check_updates;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 21) {
        // shell_tag_menu.cpp installs/removes the HKCU verbs on the next UI tick.
        prefs_->shell_tag_menu = !prefs_->shell_tag_menu;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 8) {
        prefs_->change_tracking_enabled = !prefs_->change_tracking_enabled;
        SaveAndApply(SettingsEffect::ChangeTracking);
    } else if (index == 9) {
        prefs_->search_pinyin = !prefs_->search_pinyin;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 17) {
        prefs_->list_smart_date = !prefs_->list_smart_date;
        SaveAndApply(SettingsEffect::ListStyle);
    } else if (index == 18) {
        prefs_->list_zebra_rows = !prefs_->list_zebra_rows;
        SaveAndApply(SettingsEffect::ListStyle);
    } else if (index == 19) {
        prefs_->list_size_bar = !prefs_->list_size_bar;
        SaveAndApply(SettingsEffect::ListStyle);
    } else if (index == 22) {
        prefs_->list_tag_name_color = !prefs_->list_tag_name_color;
        SaveAndApply(SettingsEffect::ListStyle);
    } else if (index == 33) {
        prefs_->list_selection_outline = !prefs_->list_selection_outline;
        SaveAndApply(SettingsEffect::ListStyle);
    } else if (index == 34) {
        prefs_->list_thumbnail_badges = !prefs_->list_thumbnail_badges;
        SaveAndApply(SettingsEffect::ListStyle);
    } else if (index == 35) {
        prefs_->staging_tray = !prefs_->staging_tray;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 23) {
        prefs_->vertical_tabs = !prefs_->vertical_tabs;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 24) {
        prefs_->show_hints = !prefs_->show_hints;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 25) {
        prefs_->tips_seen = 0;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 26) {
        prefs_->close_window_with_last_tab = !prefs_->close_window_with_last_tab;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 32) {
        prefs_->confirm_recycle_delete = !prefs_->confirm_recycle_delete;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 36) {
        prefs_->single_window = !prefs_->single_window;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 37) {
        prefs_->single_click_open = !prefs_->single_click_open;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 38) {
        prefs_->show_hidden_shares = !prefs_->show_hidden_shares;
        fs::SetShowServerHiddenShares(prefs_->show_hidden_shares);
        SaveAndApply(SettingsEffect::FileVisibility);
    } else if (index == 60) {
        prefs_->show_title_clock = !prefs_->show_title_clock;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 39) {
        prefs_->list_checkboxes = !prefs_->list_checkboxes;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 40) {
        prefs_->explorer_fallback = !prefs_->explorer_fallback;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 41) {
        prefs_->mtime_dim_old = !prefs_->mtime_dim_old;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 42) {
        prefs_->mtime_bold_today = !prefs_->mtime_bold_today;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 43) {
        prefs_->mtime_in_icons = !prefs_->mtime_in_icons;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 44) {
        prefs_->mtime_folders = !prefs_->mtime_folders;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 45) {
        prefs_->mtime_flash = !prefs_->mtime_flash;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 46) {
        prefs_->cloud_status = !prefs_->cloud_status;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 47) {
        prefs_->sticky_parent = !prefs_->sticky_parent;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 49) {
        prefs_->tree_view = !prefs_->tree_view;
        SaveAndApply(SettingsEffect::TreeView);
    } else if (index == 48) {
        prefs_->svn_status = !prefs_->svn_status;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 27) {
        prefs_->start_in_tray = !prefs_->start_in_tray;
        SaveAndApply(SettingsEffect::None);
    } else if (index == 15) {
        prefs_->global_search_enabled = !prefs_->global_search_enabled;
        if (!prefs_->Save()) {
            prefs_->global_search_enabled = !prefs_->global_search_enabled;
            global_search_error_ = l10n::Get(l10n::StringId::GlobalSearchSaveFailed);
            return;
        }
        global_search_error_.clear();
        Apply(SettingsEffect::GlobalSearch);
    } else if (index >= 60 && index < 63) {
        // Luling menu presets (精简 / 标准 / 完整).
        context_->builtin_hidden =
            BuiltinMenuPresetHidden(static_cast<BuiltinMenuPreset>(index - 60));
        context_->Save();
        Apply(SettingsEffect::ListStyle);
    } else if (index >= 64 && index < 67) {
        context_tab_ = index - 64;
    } else if (index == 67) {
        // The card's 恢复默认 resets Luling's own rows only: shown and order.
        context_->builtin_hidden = 0;
        context_->ResetBuiltinOrder();
        context_->Save();
        Apply(SettingsEffect::ListStyle);
    } else if (index == 68) {
        // The preview's 恢复默认顺序: the current tab's order only.
        SetMenuOrder({});
    } else if (index >= 10 && index < 15) {
        static constexpr ipc::CtxMenuGroup groups[] = {
            ipc::CtxMenuGroup::Software, ipc::CtxMenuGroup::OpenWith,
            ipc::CtxMenuGroup::Share, ipc::CtxMenuGroup::System, ipc::CtxMenuGroup::Print
        };
        const auto group = groups[index - 10];
        context_->SetGroupEnabled(group, !context_->GroupEnabled(group));
        context_->Save();
    } else if (index >= 100) {
        const size_t item = static_cast<size_t>(index - 100);
        // Display index, not catalog storage index: the settings page shows the
        // rows in the user's arranged order (ContextMenuPrefs::OrderedSeen), so a
        // moved row's switch must resolve through the same order.
        const auto ordered = context_->OrderedSeen();
        if (item >= ordered.size()) {
            // Rows after the seen catalog are Luling's own commands, in
            // BuiltinMenuItem order (app_runtime builds them the same way).
            const size_t builtin = item - ordered.size();
            if (builtin >= static_cast<size_t>(kBuiltinMenuItemCount)) return;
            const auto which = static_cast<BuiltinMenuItem>(builtin);
            context_->SetBuiltinVisible(which, !context_->BuiltinVisible(which));
            context_->Save();
            if (which == BuiltinMenuItem::RowNewTab || which == BuiltinMenuItem::RowStar ||
                which == BuiltinMenuItem::RowMore)
                Apply(SettingsEffect::ListStyle);
            return;
        }
        const auto& seen = *ordered[item];
        // RowEnabled (#77): a slow-disabled handler shows as off, so one
        // toggle re-enables it and clears the timeout skip via SetItemEnabled.
        const bool enabled = context_->RowEnabled(seen.key, seen.category, seen.from_com);
        context_->SetItemEnabled(seen.key, !enabled);
        if (!enabled)
            context_->SetGroupEnabled(ipc::GroupOf(seen.category), true);
        context_->Save();
    }
}

void SettingsController::ToggleVolume(int position) {
    if (!index_ || !ui_.task_completion) return;
    const auto volumes = index_->Volumes();
    if (position < 0 || position >= static_cast<int>(volumes.size())) return;
    const auto& volume = volumes[static_cast<size_t>(position)];
    if (!index_->ServiceMode() || !volume.supported) return;
    ClearError();
    SettingsTask task{SettingsTaskKind::Volume};
    task.key = volume.id;
    task.enabled = !volume.enabled;
    StartUiTask(std::move(task));
}

void SettingsController::AddExclude() {
    if (!index_ || !index_->ServiceMode() || !ui_.pick_folder || !ui_.task_completion) return;
    std::wstring path;
    if (!ui_.pick_folder(path, l10n::Get(l10n::StringId::SettingsPickExclude).c_str())) return;
    ClearError();
    SettingsTask task{SettingsTaskKind::Exclude};
    task.path = std::move(path);
    task.enabled = true;
    StartUiTask(std::move(task));
}

void SettingsController::RemoveExclude(int position) {
    if (!index_ || !index_->ServiceMode() || !ui_.task_completion) return;
    const auto paths = index_->ExcludedPaths();
    if (position < 0 || position >= static_cast<int>(paths.size())) return;
    ClearError();
    SettingsTask task{SettingsTaskKind::Exclude};
    task.path = paths[static_cast<size_t>(position)];
    StartUiTask(std::move(task));
}

void SettingsController::SystemExclusionAction(int action) {
    if (action == 2) {
        system_exclusion_expanded_ = !system_exclusion_expanded_;
        return;
    }
    if (!index_ || !index_->ServiceMode() || !ui_.task_completion) return;
    bool enabled = false;
    std::vector<std::wstring> groups;
    if (!index_->SystemExclusion(enabled, groups)) return;
    SettingsTask task{SettingsTaskKind::SystemExclusion};
    if (action == 1) {
        task.key = L"all";
        task.enabled = !enabled;
    } else {
        const int group = action - 10;
        if (!enabled || group < 0 ||
            group >= static_cast<int>(std::size(index::kSystemExclusionGroups))) return;
        task.key = index::kSystemExclusionGroups[group];
        task.enabled = std::find(groups.begin(), groups.end(), task.key) == groups.end();
    }
    ClearError();
    StartUiTask(std::move(task));
}

void SettingsController::IndexAction(int action) {
    if (!index_) return;
    if (action != 1 && migration_pending()) return;
    if (action == 1) {
        const std::wstring path = index_->IndexPath();
        if (!path.empty() && ui_.open_path) ui_.open_path(path);
        return;
    }
    if ((action != 0 && action != 2) || !ui_.task_completion) return;
    std::wstring path;
    const bool set_path = action == 2 && index_->ServiceMode();
    if (set_path && (!ui_.pick_folder ||
        !ui_.pick_folder(path, l10n::Get(l10n::StringId::SettingsPickStorage).c_str()))) return;
    ClearError();
    SettingsTask task{action == 0 ? SettingsTaskKind::RebuildIndex
        : set_path ? SettingsTaskKind::ConfigureIndexPath
                   : SettingsTaskKind::InstallService};
    task.path = std::move(path);
    StartUiTask(std::move(task));
}

void SettingsController::NetworkAction(int action, bool pin_after_add) {
    if (!network_ || !ui_.task_completion) return;
    if (action == 1) {
        ClearError();
        StartUiTask(SettingsTask{SettingsTaskKind::NetworkRebuild});
        return;
    }
    if (action != 0 || !ui_.pick_folder) return;
    std::wstring path;
    if (!ui_.pick_folder(path, l10n::Get(l10n::StringId::SettingsPickServer).c_str())) return;
    ClearError();
    SettingsTask task{SettingsTaskKind::NetworkAdd};
    task.path = std::move(path);
    task.pin = pin_after_add;
    StartUiTask(std::move(task));
}

void SettingsController::RemoveNetwork(int position) {
    if (!network_ || !ui_.task_completion) return;
    const auto roots = network_->Roots();
    if (position < 0 || position >= static_cast<int>(roots.size())) return;
    ClearError();
    SettingsTask task{SettingsTaskKind::NetworkRemove};
    task.path = roots[static_cast<size_t>(position)].path;
    StartUiTask(std::move(task));
}

void SettingsController::DiagnosticsAction(int action) {
    if (action == 0) {
        if (ui_.open_diagnostics) ui_.open_diagnostics();
        return;
    }
    if (action == 1) {
        if (!ui_.clear_diagnostics) return;
        std::wstring error;
        if (ui_.clear_diagnostics(error)) ClearError();
        else SetError(std::move(error));
        return;
    }
    if (action != 2 || !ui_.prepare_diagnostics_export ||
        !ui_.export_diagnostics || !ui_.task_completion) return;
    std::wstring destination;
    bool include_service = false;
    if (!ui_.prepare_diagnostics_export(destination, include_service) ||
        destination.empty()) return;
    ClearError();
    SettingsTask task{SettingsTaskKind::DiagnosticsExport};
    task.path = std::move(destination);
    task.enabled = include_service;
    StartUiTask(std::move(task));
}

void SettingsController::Stop() {
    std::vector<std::thread> workers;
    {
        std::lock_guard<std::mutex> lock(workers_mutex_);
        stopping_ = true;
        workers.swap(workers_);
    }
    for (auto& worker : workers) {
        if (worker.joinable()) worker.join();
    }
}

} // namespace luling::app
