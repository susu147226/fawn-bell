#include "background_video.h"

#include "../common/ffmpeg_tool.h"
#include "../common/preview_packs.h"
#include "../ui/ffmpeg_playback.h"

#include <algorithm>
#include <cwctype>
#include <cstring>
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
    bool active = true;
};

// The probe runs detached; keep the registry alive through process exit so a
// late probe never locks a destroyed mutex.
std::mutex& PlayerMutex() {
    static std::mutex* mutex = new std::mutex;
    return *mutex;
}

std::map<HWND, std::shared_ptr<Player>>& Players() {
    static auto* players = new std::map<HWND, std::shared_ptr<Player>>;
    return *players;
}

std::wstring LowerExtension(std::wstring_view path);

// Animated PNGs normally keep the .png extension, so the extension alone is
// not enough; probe the file once per path and remember the answer.
std::map<std::wstring, bool>& ApngCache() {
    static auto* cache = new std::map<std::wstring, bool>;
    return *cache;
}

bool IsApngContent(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    unsigned char header[64 * 1024];
    DWORD got = 0;
    const BOOL read = ReadFile(file, header, sizeof(header), &got, nullptr);
    CloseHandle(file);
    static const unsigned char signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (!read || got < 8 || std::memcmp(header, signature, sizeof(signature)) != 0) return false;
    // acTL must precede the first IDAT in a valid APNG.
    for (DWORD i = 8; i + 4 <= got; ++i) {
        if (std::memcmp(header + i, "acTL", 4) == 0) return true;
        if (std::memcmp(header + i, "IDAT", 4) == 0) return false;
    }
    return false;
}

bool AnimatedBackgroundPath(const std::wstring& path) {
    if (IsBackgroundVideoPath(path)) return true;
    if (LowerExtension(path) != L".png") return false;
    std::lock_guard lock(PlayerMutex());
    auto& cache = ApngCache();
    const auto it = cache.find(path);
    if (it != cache.end()) return it->second;
    const bool apng = IsApngContent(path);
    if (cache.size() > 16) cache.clear();
    cache[path] = apng;
    return apng;
}

std::wstring LowerExtension(std::wstring_view path) {
    const size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring_view::npos || dot + 1 >= path.size()) return {};
    std::wstring ext(path.substr(dot));
    for (wchar_t& c : ext) c = static_cast<wchar_t>(std::towlower(c));
    return ext;
}

bool SameSize(SIZE a, SIZE b) { return a.cx == b.cx && a.cy == b.cy; }

// The wallpaper is stretched over the window; decoding the full window at 4K
// wastes a lot of pipe and upload bandwidth for little visible gain. Animated
// WebP is decoded by the material's libwebp path instead of FFmpeg.
SIZE WallpaperVideoBox(SIZE client) {
    const LONG long_edge = (std::max)(client.cx, client.cy);
    constexpr LONG kMaxEdge = 1280;
    if (long_edge <= kMaxEdge || long_edge <= 0) return client;
    const double scale = static_cast<double>(kMaxEdge) / static_cast<double>(long_edge);
    return {(std::max)(16L, static_cast<LONG>(client.cx * scale)),
            (std::max)(16L, static_cast<LONG>(client.cy * scale))};
}

} // namespace

bool IsBackgroundVideoPath(const std::wstring& path) {
    const std::wstring ext = LowerExtension(path);
    if (ext.empty()) return false;
    if (ext == L".apng") return true;
    return ffmpeg::IsVideoExtension(ext);
}

void SyncBackgroundVideo(HWND window, const std::wstring& path, SIZE client) {
    if (!window) return;
    if (!AnimatedBackgroundPath(path)) {
        StopBackgroundVideo(window);
        return;
    }
    const SIZE box = WallpaperVideoBox(client);
    std::lock_guard lock(PlayerMutex());
    auto& player = Players()[window];
    if (!player) player = std::make_shared<Player>();
    if (player->path != path) {
        player->path = path;
        player->info.reset();
        player->playback.reset();
        player->probing = false;
        player->failed = false;
        player->size = box;
    } else if (!SameSize(player->size, box)) {
        player->size = box;
        if (player->playback) player->playback->Start(0, 1.0f, box, true, 1.0, true);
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
        std::lock_guard lock(PlayerMutex());
        probed->probing = false;
        if (ok) probed->info = std::move(info);
        else probed->failed = true;
    }).detach();
}

std::shared_ptr<const ui::FfmpegFrame> TickBackgroundVideo(HWND window) {
    std::lock_guard lock(PlayerMutex());
    const auto it = Players().find(window);
    if (it == Players().end()) return nullptr;
    const std::shared_ptr<Player>& player = it->second;
    if (!player || player->failed || !player->info) return nullptr;
    if (!player->active) return nullptr;
    if (!player->playback) {
        const std::wstring ffmpeg = packs::PackToolPath(packs::PackId::Media, L"ffmpeg.exe");
        if (ffmpeg.empty()) return nullptr;
        player->playback =
            std::make_unique<ui::FfmpegPlayback>(ffmpeg, player->path, *player->info);
        player->playback->SetVolume(0.0f, true);
        if (!player->playback->Start(0, 1.0f, player->size, true, 1.0, true)) {
            player->playback.reset();
            player->failed = true;
            return nullptr;
        }
    }
    auto frame = player->playback->Pump();
    if (!frame && player->playback->Ended()) {
        player->playback->Start(0, 1.0f, player->size, true, 1.0, true);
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
        std::lock_guard lock(PlayerMutex());
        const auto it = Players().find(window);
        if (it == Players().end()) return;
        removed = std::move(it->second);
        Players().erase(it);
    }
}

void SetBackgroundVideoActive(HWND window, bool active) {
    if (!window) return;
    std::lock_guard lock(PlayerMutex());
    const auto it = Players().find(window);
    if (it == Players().end()) return;
    const std::shared_ptr<Player>& player = it->second;
    if (!player) return;
    player->active = active;
    // Hidden windows stop the decoder and its ffmpeg process outright. The
    // probed info is kept, so showing the window restarts without re-probing.
    if (!active) player->playback.reset();
}

} // namespace luling::app
