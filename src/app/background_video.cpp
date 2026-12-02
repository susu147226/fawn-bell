#include "background_video.h"

#include "../common/ffmpeg_tool.h"
#include "../common/preview_packs.h"
#include "../ui/ffmpeg_playback.h"

#include <cwctype>
#include <map>
#include <mutex>
#include <thread>

namespace luling::app {
namespace {

struct Player {
    std::wstring path;
    SIZE size{};
    std::shared_ptr<ui::FfmpegMediaInfo> info;
    std::unique_ptr<ui::FfmpegPlayback> playback;
    bool probing = false;
    bool failed = false;
};

std::mutex g_mutex;
std::map<HWND, std::shared_ptr<Player>> g_players;

std::wstring LowerExtension(std::wstring_view path) {
    const size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring_view::npos || dot + 1 >= path.size()) return {};
    std::wstring ext(path.substr(dot));
    for (wchar_t& c : ext) c = static_cast<wchar_t>(std::towlower(c));
    return ext;
}

bool SameSize(SIZE a, SIZE b) { return a.cx == b.cx && a.cy == b.cy; }

} // namespace

bool IsBackgroundVideoPath(const std::wstring& path) {
    const std::wstring ext = LowerExtension(path);
    if (ext.empty()) return false;
    if (ext == L".apng" || ext == L".webp") return true;
    return ffmpeg::IsVideoExtension(ext);
}

void SyncBackgroundVideo(HWND window, const std::wstring& path, SIZE client) {
    if (!window) return;
    if (!IsBackgroundVideoPath(path)) {
        StopBackgroundVideo(window);
        return;
    }
    std::lock_guard lock(g_mutex);
    auto& player = g_players[window];
    if (!player) player = std::make_shared<Player>();
    if (player->path != path) {
        player->path = path;
        player->info.reset();
        player->playback.reset();
        player->probing = false;
        player->failed = false;
        player->size = client;
    } else if (!SameSize(player->size, client)) {
        player->size = client;
        if (player->playback) player->playback->Start(0, 1.0f, client, true, 1.0);
    }
    if (player->info || player->probing || player->failed) return;
    const std::wstring ffmpeg = packs::PackToolPath(packs::PackId::Media, L"ffmpeg.exe");
    if (ffmpeg.empty()) {
        // No media pack: the still-image decoder keeps whatever it can show.
        player->failed = true;
        return;
    }
    player->probing = true;
    auto probed = player;
    const std::wstring probe_path = path;
    std::thread([probed, ffmpeg, probe_path] {
        auto info = std::make_shared<ui::FfmpegMediaInfo>();
        // Animated pictures probe with no duration (APNG); a still image is
        // filtered out by duration below only when the container reports one.
        const bool ok = ui::ProbeFfmpegMedia(ffmpeg, probe_path, *info) && info->video &&
                        (info->duration > 500000 || info->audio || info->fps > 0.5);
        std::lock_guard lock(g_mutex);
        probed->probing = false;
        if (ok) probed->info = std::move(info);
        else probed->failed = true;
    }).detach();
}

std::shared_ptr<const ui::FfmpegFrame> TickBackgroundVideo(HWND window) {
    std::lock_guard lock(g_mutex);
    const auto it = g_players.find(window);
    if (it == g_players.end()) return nullptr;
    const std::shared_ptr<Player>& player = it->second;
    if (!player || player->failed || !player->info) return nullptr;
    if (!player->playback) {
        const std::wstring ffmpeg = packs::PackToolPath(packs::PackId::Media, L"ffmpeg.exe");
        if (ffmpeg.empty()) return nullptr;
        player->playback =
            std::make_unique<ui::FfmpegPlayback>(ffmpeg, player->path, *player->info);
        player->playback->SetVolume(0.0f, true);
        if (!player->playback->Start(0, 1.0f, player->size, true, 1.0)) {
            player->playback.reset();
            player->failed = true;
            return nullptr;
        }
    }
    auto frame = player->playback->Pump();
    if (!frame && player->playback->Ended()) {
        player->playback->Start(0, 1.0f, player->size, true, 1.0);
        frame = player->playback->Pump();
    }
    if (player->playback->Failed()) {
        player->playback.reset();
        player->failed = true;
        return nullptr;
    }
    return frame;
}

void StopBackgroundVideo(HWND window) {
    if (!window) return;
    std::shared_ptr<Player> removed;
    {
        std::lock_guard lock(g_mutex);
        const auto it = g_players.find(window);
        if (it == g_players.end()) return;
        removed = std::move(it->second);
        g_players.erase(it);
    }
}

} // namespace luling::app
